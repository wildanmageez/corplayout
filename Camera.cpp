#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "Worker.h"
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>

static const DWORD VIDEO = (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM;

template< class T >
class Com
{
public:
	Com() = default;
	Com( const Com& ) = delete;
	Com& operator=( const Com& ) = delete;
	~Com() { Reset(); }
	void Reset()
	{
		if( p )
			p->Release();
		p = nullptr;
	}
	T** Put() { Reset(); return &p; }
	T* operator->() const { return p; }
	T* Get() const { return p; }
	explicit operator bool() const { return p != nullptr; }

private:
	T* p = nullptr;
};

class Camera : public Worker
{
public:
	using Worker::Worker;

private:
	friend class ReaderCallback;
	friend struct Device;
	void Run() override;

	IMFSourceReader* reader = nullptr;//hanya valid selama perangkat terbuka
	uint64_t session = 0;
	bool failed = false;
	VideoFrame layout;//format aktif, tanpa data
};

static std::string ToUtf8( const wchar_t* text )
{
	const int size = WideCharToMultiByte( CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr );
	if( size <= 1 )
		return "";
	std::string out( size, '\0' );
	WideCharToMultiByte( CP_UTF8, 0, text, -1, &out[ 0 ], size, nullptr, nullptr );
	out.resize( size - 1 );
	return out;
}

static bool ReadLayout( IMFSourceReader* reader, VideoFrame& out )
{
	Com< IMFMediaType > type;
	GUID subtype;
	UINT32 w = 0, h = 0;
	if( FAILED( reader->GetCurrentMediaType( VIDEO, type.Put() ) ) ||
		FAILED( type->GetGUID( MF_MT_SUBTYPE, &subtype ) ) ||
		FAILED( MFGetAttributeSize( type.Get(), MF_MT_FRAME_SIZE, &w, &h ) ) || w == 0 || h == 0 )
		return false;

	out = VideoFrame();
	int minStride = (int)w;
	if( subtype == MFVideoFormat_NV12 )
		out.format = VideoFrame::NV12;
	else if( subtype == MFVideoFormat_YUY2 )
	{
		out.format = VideoFrame::YUY2;
		minStride = (int)w * 2;
	}
	else if( subtype == MFVideoFormat_RGB32 )
	{
		out.format = VideoFrame::BGRA;
		minStride = (int)w * 4;
	}
	else
		return false;

	const int stride = (int)MFGetAttributeUINT32( type.Get(), MF_MT_DEFAULT_STRIDE, (UINT32)minStride );
	out.bottomUp = stride < 0;
	out.stride = std::max( std::abs( stride ), minStride );
	out.width = (int)w;
	out.height = out.rows = (int)h;

	//decoder sering memberi 1088 baris untuk video 1080
	MFVideoArea area = {};
	if( SUCCEEDED( type->GetBlob( MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8*)&area, sizeof( area ), nullptr ) ) &&
		area.OffsetX.value == 0 && area.OffsetY.value == 0 && area.Area.cx > 0 && area.Area.cy > 0 &&
		area.Area.cx <= (LONG)w && area.Area.cy <= (LONG)h )
	{
		out.width = (int)area.Area.cx;
		out.height = (int)area.Area.cy;
	}
	out.fullRange = MFGetAttributeUINT32( type.Get(), MF_MT_VIDEO_NOMINAL_RANGE, 0 ) == MFNominalRange_0_255;
	const UINT32 matrix = MFGetAttributeUINT32( type.Get(), MF_MT_YUV_MATRIX, 0 );
	out.bt601 = matrix == MFVideoTransferMatrix_BT601 || ( matrix == 0 && h < 720 );
	return true;
}

class ReaderCallback : public IMFSourceReaderCallback
{
public:
	ReaderCallback( Camera* camera, uint64_t session ) :
		camera( camera ), session( session ) {}
	virtual ~ReaderCallback() = default;

	STDMETHODIMP QueryInterface( REFIID iid, void** out ) override
	{
		if( iid != __uuidof( IUnknown ) && iid != __uuidof( IMFSourceReaderCallback ) )
		{
			*out = nullptr;
			return E_NOINTERFACE;
		}
		*out = static_cast< IMFSourceReaderCallback* >( this );
		AddRef();
		return S_OK;
	}
	STDMETHODIMP_( ULONG ) AddRef() override { return ++references; }
	STDMETHODIMP_( ULONG ) Release() override
	{
		const ULONG left = --references;
		if( left == 0 )
			delete this;
		return left;
	}
	STDMETHODIMP OnFlush( DWORD ) override { return S_OK; }
	STDMETHODIMP OnEvent( DWORD, IMFMediaEvent* ) override { return S_OK; }

	STDMETHODIMP OnReadSample( HRESULT status, DWORD, DWORD flags, LONGLONG, IMFSample* sample ) override
	{
		VideoFrame layout;
		{
			std::lock_guard< std::mutex > lock( camera->mutex );
			if( session != camera->session || !camera->reader )
				return S_OK;
			if( flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED && !ReadLayout( camera->reader, camera->layout ) )
				status = E_FAIL;
			layout = camera->layout;
		}

		std::shared_ptr< VideoFrame > frame;
		if( SUCCEEDED( status ) && sample )
			frame = Copy( sample, layout );

		std::lock_guard< std::mutex > lock( camera->mutex );
		if( session != camera->session || !camera->reader )
			return S_OK;
		if( frame )
		{
			camera->Publish( frame );
		}
		if( FAILED( status ) || flags & ( MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM ) ||
			FAILED( camera->reader->ReadSample( VIDEO, 0, nullptr, nullptr, nullptr, nullptr ) ) )
		{
			camera->failed = true;
			camera->wake.notify_all();
		}
		return S_OK;
	}

private:
	static std::shared_ptr< VideoFrame > Copy( IMFSample* sample, const VideoFrame& layout )
	{
		Com< IMFMediaBuffer > buffer;
		BYTE* bytes = nullptr;
		DWORD length = 0;
		if( FAILED( sample->ConvertToContiguousBuffer( buffer.Put() ) ) ||
			FAILED( buffer->Lock( &bytes, nullptr, &length ) ) )
			return nullptr;
		const size_t needed = (size_t)layout.stride * layout.rows * ( layout.format == VideoFrame::NV12 ? 3 : 2 ) / 2;
		std::shared_ptr< VideoFrame > frame;
		if( length >= needed )
		{
			frame = std::make_shared< VideoFrame >( layout );
			frame->data.assign( bytes, bytes + needed );
		}
		buffer->Unlock();
		return frame;
	}

	Camera* const camera;
	const uint64_t session;
	std::atomic< ULONG > references{ 1 };
};

static std::string DeviceText( IMFActivate* device, REFGUID key )
{
	WCHAR* value = nullptr;
	UINT32 length = 0;
	std::string out;
	if( SUCCEEDED( device->GetAllocatedString( key, &value, &length ) ) )
		out = ToUtf8( value );
	CoTaskMemFree( value );
	return out;
}

template< class Visit >
static void ForEachCamera( Visit visit )
{
	Com< IMFAttributes > attributes;
	IMFActivate** devices = nullptr;
	UINT32 count = 0;
	if( FAILED( MFCreateAttributes( attributes.Put(), 1 ) ) ||
		FAILED( attributes->SetGUID( MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID ) ) ||
		FAILED( MFEnumDeviceSources( attributes.Get(), &devices, &count ) ) )
		return;
	for( UINT32 i = 0; i < count; ++i )
	{
		//id = alamat port, jadi urutannya sama tiap kali Resolume dibuka
		visit( devices[ i ], DeviceText( devices[ i ], MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK ) );
		devices[ i ]->Release();
	}
	CoTaskMemFree( devices );
}

std::vector< FoundInput > ScanCameras()
{
	std::vector< FoundInput > found;
	ForEachCamera( [ & ]( IMFActivate* device, const std::string& id ) {
		found.push_back( { id, DeviceText( device, MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME ) } );
	} );
	return found;
}

//Pilih mode kamera: utamakan 1080p, lalu fps tertinggi sampai 60
static double Score( IMFMediaType* type )
{
	UINT32 w = 0, h = 0, num = 0, den = 1;
	GUID subtype = {};
	MFGetAttributeSize( type, MF_MT_FRAME_SIZE, &w, &h );
	MFGetAttributeRatio( type, MF_MT_FRAME_RATE, &num, &den );
	type->GetGUID( MF_MT_SUBTYPE, &subtype );
	const double area = (double)w * h / ( 1920.0 * 1080.0 );
	const double fps = den ? (double)num / den : 0.0;
	const bool raw = subtype == MFVideoFormat_NV12 || subtype == MFVideoFormat_YUY2;
	return ( area > 1.01 ? 90.0 : area * 100.0 ) + std::min( fps, 60.0 ) / 60.0 * 50.0 - ( fps < 23.0 ? 100.0 : 0.0 ) + ( raw ? 1.0 : 0.0 );
}

static bool SelectFormat( IMFSourceReader* reader, VideoFrame& layout )
{
	Com< IMFSourceReaderEx > extended;
	if( FAILED( reader->QueryInterface( __uuidof( IMFSourceReaderEx ), (void**)extended.Put() ) ) )
		return false;

	std::vector< std::pair< double, DWORD > > modes;
	for( DWORD i = 0;; ++i )
	{
		Com< IMFMediaType > type;
		if( FAILED( reader->GetNativeMediaType( VIDEO, i, type.Put() ) ) )
			break;
		modes.push_back( { Score( type.Get() ), i } );
	}
	std::stable_sort( modes.begin(), modes.end(), []( const std::pair< double, DWORD >& a, const std::pair< double, DWORD >& b ) { return a.first > b.first; } );

	for( const auto& mode : modes )
	{
		Com< IMFMediaType > native;
		GUID subtype = {};
		DWORD flags = 0;
		if( FAILED( reader->GetNativeMediaType( VIDEO, mode.second, native.Put() ) ) ||
			FAILED( native->GetGUID( MF_MT_SUBTYPE, &subtype ) ) ||
			FAILED( extended->SetNativeMediaType( VIDEO, native.Get(), &flags ) ) )
			continue;
		const GUID preferred = subtype == MFVideoFormat_YUY2 ? MFVideoFormat_YUY2 : MFVideoFormat_NV12;
		const GUID outputs[] = { preferred, MFVideoFormat_YUY2, MFVideoFormat_RGB32 };
		for( const GUID& output : outputs )
		{
			Com< IMFMediaType > type;
			if( SUCCEEDED( MFCreateMediaType( type.Put() ) ) &&
				SUCCEEDED( type->SetGUID( MF_MT_MAJOR_TYPE, MFMediaType_Video ) ) &&
				SUCCEEDED( type->SetGUID( MF_MT_SUBTYPE, output ) ) &&
				SUCCEEDED( reader->SetCurrentMediaType( VIDEO, nullptr, type.Get() ) ) &&
				ReadLayout( reader, layout ) )
				return true;
		}
	}
	return false;
}

struct Device
{
	Com< IMFMediaSource > source;
	Com< IMFSourceReader > reader;

	bool Open( Camera* camera )
	{
		const std::string wanted = camera->id();
		Com< IMFActivate > activate;
		if( !wanted.empty() )
			ForEachCamera( [ & ]( IMFActivate* device, const std::string& id ) {
				if( id == wanted && !activate )
				{
					device->AddRef();
					*activate.Put() = device;
				}
			} );
		if( !activate )
			return false;
		uint64_t session;
		{
			std::lock_guard< std::mutex > lock( camera->mutex );
			session = ++camera->session;
			camera->failed = false;
		}

		Com< IMFAttributes > attributes;
		VideoFrame layout;
		ReaderCallback* callback = new ReaderCallback( camera, session );
		const bool ok =
			SUCCEEDED( activate->ActivateObject( __uuidof( IMFMediaSource ), (void**)source.Put() ) ) &&
			SUCCEEDED( MFCreateAttributes( attributes.Put(), 3 ) ) &&
			SUCCEEDED( attributes->SetUnknown( MF_SOURCE_READER_ASYNC_CALLBACK, callback ) ) &&
			SUCCEEDED( attributes->SetUINT32( MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE ) ) &&
			SUCCEEDED( attributes->SetUINT32( MF_LOW_LATENCY, TRUE ) ) &&
			SUCCEEDED( MFCreateSourceReaderFromMediaSource( source.Get(), attributes.Get(), reader.Put() ) ) &&
			SelectFormat( reader.Get(), layout );
		callback->Release();
		if( ok )
		{
			std::lock_guard< std::mutex > lock( camera->mutex );
			camera->layout = layout;
			camera->reader = reader.Get();
			camera->lastFrame = Clock::now();
			if( SUCCEEDED( reader->ReadSample( VIDEO, 0, nullptr, nullptr, nullptr, nullptr ) ) )
				return true;
		}
		Close( camera );
		return false;
	}

	void Close( Camera* camera )
	{
		{
			std::lock_guard< std::mutex > lock( camera->mutex );
			camera->reader = nullptr;
			++camera->session;
			camera->frame.reset();
		}
		reader.Reset();
		if( source )
			source->Shutdown();
		source.Reset();
	}
};

bool StartMedia()
{
	if( FAILED( CoInitializeEx( nullptr, COINIT_MULTITHREADED ) ) )
		return false;
	if( SUCCEEDED( MFStartup( MF_VERSION, MFSTARTUP_LITE ) ) )
		return true;
	CoUninitialize();
	return false;
}

void StopMedia( bool started )
{
	if( !started )
		return;
	MFShutdown();
	CoUninitialize();
}

void Camera::Run()
{
	const bool media = StartMedia();
	{
		Device device;
		bool open = false;
		for( ;; )
		{
			if( !open )
				open = media && device.Open( this );

			std::unique_lock< std::mutex > lock( mutex );
			wake.wait_for( lock, std::chrono::milliseconds( open ? 250 : 500 ), [ & ] { return open && failed; } );
			const bool idle = Idle();
			if( open && ( idle || failed || Clock::now() - lastFrame > std::chrono::seconds( 8 ) ) )
			{
				lock.unlock();
				device.Close( this );
				open = false;
				lock.lock();
			}
			if( !open && Idle() )
			{
				running = false;
				break;
			}
		}
	}
	StopMedia( media );
}

LiveInput* CreateCamera( std::function< std::string() > id )
{
	return new Camera( std::move( id ) );
}
