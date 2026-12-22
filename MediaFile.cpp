#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "Worker.h"
#include "WindowsMedia.h"
#include <wincodec.h>
#include <propvarutil.h>
#include <algorithm>
#include <cmath>
#include <deque>

static std::wstring ToWide( const std::string& text )
{
	const int size = MultiByteToWideChar( CP_UTF8, 0, text.c_str(), -1, nullptr, 0 );
	std::wstring out( size > 0 ? size : 1, L'\0' );
	MultiByteToWideChar( CP_UTF8, 0, text.c_str(), -1, &out[ 0 ], size );
	out.resize( out.size() - 1 );
	return out;
}

//Foto apa pun yang dikenal Windows (JPG, PNG, BMP, TIFF, ...). null = bukan foto.
static std::shared_ptr< VideoFrame > LoadPhoto( const std::wstring& path )
{
	Com< IWICImagingFactory > factory;
	Com< IWICBitmapDecoder > decoder;
	Com< IWICBitmapFrameDecode > source;
	if( FAILED( CoCreateInstance( CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, __uuidof( IWICImagingFactory ), (void**)factory.Put() ) ) ||
		FAILED( factory->CreateDecoderFromFilename( path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, decoder.Put() ) ) ||
		FAILED( decoder->GetFrame( 0, source.Put() ) ) )
		return nullptr;

	//foto HP disimpan miring dengan catatan arah di EXIF
	UINT orientation = 1;
	Com< IWICMetadataQueryReader > metadata;
	if( SUCCEEDED( source->GetMetadataQueryReader( metadata.Put() ) ) )
	{
		PROPVARIANT value;
		PropVariantInit( &value );
		if( SUCCEEDED( metadata->GetMetadataByName( L"/app1/ifd/{ushort=274}", &value ) ) && value.vt == VT_UI2 )
			orientation = value.uiVal;
		PropVariantClear( &value );
	}
	static const WICBitmapTransformOptions transforms[] = {
		WICBitmapTransformRotate0, WICBitmapTransformRotate0, WICBitmapTransformFlipHorizontal, WICBitmapTransformRotate180, WICBitmapTransformFlipVertical,
		(WICBitmapTransformOptions)( WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal ), WICBitmapTransformRotate90,
		(WICBitmapTransformOptions)( WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal ), WICBitmapTransformRotate270 };

	//4096 piksel sudah lebih dari cukup untuk satu kotak
	UINT w = 0, h = 0;
	source->GetSize( &w, &h );
	if( w == 0 || h == 0 )
		return nullptr;
	const double scale = std::min( 1.0, 4096.0 / std::max( w, h ) );
	Com< IWICFormatConverter > converter;
	Com< IWICBitmapScaler > scaler;
	Com< IWICBitmap > cache;
	Com< IWICBitmapFlipRotator > rotator;
	if( FAILED( factory->CreateFormatConverter( converter.Put() ) ) ||
		FAILED( converter->Initialize( source.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom ) ) ||
		FAILED( factory->CreateBitmapScaler( scaler.Put() ) ) ||
		FAILED( scaler->Initialize( converter.Get(), std::max( 1u, (UINT)std::lround( w * scale ) ), std::max( 1u, (UINT)std::lround( h * scale ) ), WICBitmapInterpolationModeFant ) ) ||
		FAILED( factory->CreateBitmapFromSource( scaler.Get(), WICBitmapCacheOnLoad, cache.Put() ) ) ||
		FAILED( factory->CreateBitmapFlipRotator( rotator.Put() ) ) ||
		FAILED( rotator->Initialize( cache.Get(), transforms[ orientation <= 8 ? orientation : 1 ] ) ) ||
		FAILED( rotator->GetSize( &w, &h ) ) )
		return nullptr;

	auto frame = std::make_shared< VideoFrame >();
	frame->format = VideoFrame::BGRA;
	frame->alpha = true;
	frame->width = (int)w;
	frame->height = frame->rows = (int)h;
	frame->stride = (int)w * 4;
	frame->data.resize( (size_t)frame->stride * h );
	if( FAILED( rotator->CopyPixels( nullptr, (UINT)frame->stride, (UINT)frame->data.size(), frame->data.data() ) ) )
		return nullptr;
	return frame;
}

static const double TICKS = 1e7;//satuan waktu Media Foundation

class MediaFileImpl : public MediaFile, public std::enable_shared_from_this< MediaFileImpl >
{
public:
	explicit MediaFileImpl( const std::string& path ) : path( ToWide( path ) ) {}

	void Start()
	{
		const std::shared_ptr< MediaFileImpl > self = shared_from_this();
		if( !StartThread( [ self ] { self->Run(); } ) )
			failed = true;
	}

	void Close() override
	{
		std::lock_guard< std::mutex > lock( mutex );
		stop = true;
		wake.notify_all();
	}

	void Use( bool ) override {}

	void Control( bool newPlay, bool newLoop, float newSpeed ) override
	{
		std::lock_guard< std::mutex > lock( mutex );
		play = newPlay;
		speed = std::max( newSpeed, 0.01f );
		if( loop != newLoop )
		{
			loop = newLoop;
			wake.notify_all();
		}
	}

	void Seek( float position ) override
	{
		std::lock_guard< std::mutex > lock( mutex );
		if( !video && opened )
			return;
		seek = std::min( std::max( (double)position, 0.0 ), 0.999 );
		queue.clear();
		wake.notify_all();
	}

	bool Failed() override
	{
		std::lock_guard< std::mutex > lock( mutex );
		return failed;
	}
	double Position() override
	{
		std::lock_guard< std::mutex > lock( mutex );
		return clock;
	}
	double Duration() override
	{
		std::lock_guard< std::mutex > lock( mutex );
		return duration;
	}

	//Jam video berjalan mengikuti render, jadi video berhenti sendiri saat clip tidak tampil.
	std::shared_ptr< const VideoFrame > Frame( uint64_t& out ) override
	{
		std::lock_guard< std::mutex > lock( mutex );
		const auto now = Clock::now();
		const double dt = std::chrono::duration< double >( now - lastCall ).count();
		lastCall = now;
		if( play && dt < 0.5 )
			clock += dt * speed;

		bool taken = false;
		while( !queue.empty() )
		{
			const Queued& next = queue.front();
			const double end = shownTime + step;//akhir frame yang sedang tampil
			if( next.jump )
				clock = next.time;
			else if( next.wrap && clock >= end )
				clock = next.time + std::min( clock - end, step );
			else if( next.wrap || next.time > clock )
				break;
			shown = next.frame;
			shownTime = next.time;
			++serial;
			queue.pop_front();
			taken = true;
		}
		//kalau decoder tidak sempat, video melambat, bukan melompat
		if( queue.empty() )
			clock = std::min( clock, shownTime + step );
		if( taken )
			wake.notify_all();
		out = serial;
		return shown;
	}

private:
	struct Queued
	{
		std::shared_ptr< const VideoFrame > frame;
		double time;
		bool jump, wrap;//jump = tampilkan sekarang juga, wrap = awal putaran baru
	};

	void Run()
	{
		const bool media = StartMedia();
		if( std::shared_ptr< VideoFrame > photo = LoadPhoto( path ) )
		{
			std::lock_guard< std::mutex > lock( mutex );
			shown = photo;
			++serial;
			opened = true;
		}
		else if( !media || !Play() )
		{
			std::lock_guard< std::mutex > lock( mutex );
			failed = true;
		}
		StopMedia( media );
	}

	static bool Jump( IMFSourceReader* reader, double seconds )
	{
		PROPVARIANT value;
		PropVariantInit( &value );
		value.vt = VT_I8;
		value.hVal.QuadPart = (LONGLONG)( seconds * TICKS );
		return SUCCEEDED( reader->SetCurrentPosition( GUID_NULL, value ) );
	}

	bool Play()
	{
		Com< IMFAttributes > attributes;
		Com< IMFSourceReader > reader;
		if( FAILED( MFCreateAttributes( attributes.Put(), 1 ) ) ||
			FAILED( attributes->SetUINT32( MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE ) ) ||
			FAILED( MFCreateSourceReaderFromURL( path.c_str(), attributes.Get(), reader.Put() ) ) )
			return false;
		reader->SetStreamSelection( (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE );
		reader->SetStreamSelection( VIDEO, TRUE );

		VideoFrame layout;
		bool ready = false;
		for( const GUID& format : { MFVideoFormat_NV12, MFVideoFormat_YUY2, MFVideoFormat_RGB32 } )
		{
			Com< IMFMediaType > type;
			ready = SUCCEEDED( MFCreateMediaType( type.Put() ) ) &&
				SUCCEEDED( type->SetGUID( MF_MT_MAJOR_TYPE, MFMediaType_Video ) ) &&
				SUCCEEDED( type->SetGUID( MF_MT_SUBTYPE, format ) ) &&
				SUCCEEDED( reader->SetCurrentMediaType( VIDEO, nullptr, type.Get() ) ) && ReadLayout( reader.Get(), layout );
			if( ready )
				break;
		}
		if( !ready )
			return false;

		double length = 0.0, frameTime = 1.0 / 30.0;
		PROPVARIANT value;
		PropVariantInit( &value );
		if( SUCCEEDED( reader->GetPresentationAttribute( (DWORD)MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &value ) ) && value.vt == VT_UI8 )
			length = (double)value.uhVal.QuadPart / TICKS;
		PropVariantClear( &value );
		Com< IMFMediaType > native;
		UINT32 num = 0, den = 0;
		if( SUCCEEDED( reader->GetNativeMediaType( VIDEO, 0, native.Put() ) ) &&
			SUCCEEDED( MFGetAttributeRatio( native.Get(), MF_MT_FRAME_RATE, &num, &den ) ) && num > 0 && den > 0 )
			frameTime = std::min( std::max( (double)den / num, 1.0 / 240.0 ), 1.0 );
		{
			std::lock_guard< std::mutex > lock( mutex );
			duration = length;
			step = frameTime;
			opened = video = true;
		}

		bool jump = true, wrap = false, ended = false;
		double target = 0.0;
		for( ;; )
		{
			double wanted;
			{
				std::unique_lock< std::mutex > lock( mutex );
				wake.wait( lock, [ & ] { return stop || seek >= 0.0 || ( ended ? loop : queue.size() < 4 ); } );
				if( stop )
					return true;
				wanted = seek;
				seek = -1.0;
			}
			if( wanted >= 0.0 || ended )
			{
				jump = wanted >= 0.0;
				wrap = !jump;
				target = jump ? wanted * length : 0.0;
				ended = false;
				if( !Jump( reader.Get(), target ) )
					return false;
			}

			DWORD flags = 0;
			LONGLONG time = 0;
			Com< IMFSample > sample;
			if( FAILED( reader->ReadSample( VIDEO, 0, nullptr, &flags, &time, sample.Put() ) ) || flags & MF_SOURCE_READERF_ERROR )
				return false;
			if( flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED && !ReadLayout( reader.Get(), layout ) )
				return false;
			const double seconds = time / TICKS;
			//setelah lompat, decoder mulai dari keyframe sebelum tujuan
			if( sample && ( !jump || seconds + frameTime > target ) )
			{
				if( std::shared_ptr< VideoFrame > frame = CopySample( sample.Get(), layout ) )
				{
					std::lock_guard< std::mutex > lock( mutex );
					if( seek < 0.0 )
						queue.push_back( { frame, seconds, jump, wrap } );
					jump = wrap = false;
				}
			}
			if( flags & MF_SOURCE_READERF_ENDOFSTREAM )
				ended = true;
		}
	}

	const std::wstring path;
	std::mutex mutex;
	std::condition_variable wake;
	bool stop = false, opened = false, video = false, failed = false;
	bool play = true, loop = true;
	double speed = 1.0, seek = -1.0;
	double duration = 0.0, step = 1.0 / 30.0;
	double clock = 0.0, shownTime = 0.0;
	Clock::time_point lastCall;
	std::deque< Queued > queue;
	std::shared_ptr< const VideoFrame > shown;
	uint64_t serial = 0;
};

std::shared_ptr< MediaFile > MediaFile::Open( const std::string& path )
{
	auto file = std::make_shared< MediaFileImpl >( path );
	file->Start();
	return file;
}
