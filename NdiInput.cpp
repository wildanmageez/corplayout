#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "Worker.h"
#include <windows.h>
#include <algorithm>
#include <cstdlib>

//NDI dimuat saat dipakai, jadi plugin tetap jalan di PC tanpa NDI Runtime.
//Struktur di bawah mengikuti Processing.NDI.structs.h, .Find.h dan .Recv.h dari NDI SDK.
namespace ndi
{
struct Source
{
	const char* name;
	const char* url;
};
struct FindCreate
{
	bool showLocal;
	const char* groups;
	const char* extraIps;
};
struct RecvCreate
{
	Source source;
	int colorFormat;
	int bandwidth;
	bool allowFields;
	const char* name;
};
struct Video
{
	int width, height;
	uint32_t fourCC;
	int frameRateN, frameRateD;
	float aspect;
	int frameFormat;
	int64_t timecode;
	uint8_t* data;
	int stride;
	const char* metadata;
	int64_t timestamp;
};
static const int COLOR_UYVY_BGRA = 1, BANDWIDTH_HIGHEST = 100, FRAME_VIDEO = 1, FRAME_ERROR = 4;
constexpr uint32_t FourCC( char a, char b, char c, char d )
{
	return (uint32_t)(uint8_t)a | (uint32_t)(uint8_t)b << 8 | (uint32_t)(uint8_t)c << 16 | (uint32_t)(uint8_t)d << 24;
}

static bool ( *initialize )();
static void* ( *findCreate )( const FindCreate* );
static void ( *findDestroy )( void* );
static const Source* ( *findSources )( void*, uint32_t* );
static void* ( *recvCreate )( const RecvCreate* );
static void ( *recvDestroy )( void* );
static int ( *recvCapture )( void*, Video*, void*, void*, uint32_t );
static void ( *recvFree )( void*, const Video* );
}

static HMODULE LoadNdiLibrary()
{
	const wchar_t* const file = L"Processing.NDI.Lib.x64.dll";
	if( HMODULE module = GetModuleHandleW( file ) )
		return module;
	for( const wchar_t* variable : { L"NDI_RUNTIME_DIR_V6", L"NDI_RUNTIME_DIR_V5", L"NDI_RUNTIME_DIR_V4", L"NDI_RUNTIME_DIR_V3" } )
	{
		wchar_t folder[ MAX_PATH ];
		const DWORD length = GetEnvironmentVariableW( variable, folder, MAX_PATH );
		if( length == 0 || length >= MAX_PATH )
			continue;
		if( HMODULE module = LoadLibraryExW( ( std::wstring( folder ) + L"\\" + file ).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH ) )
			return module;
	}
	//folder Resolume sendiri
	return LoadLibraryExW( file, nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32 );
}

template< class T >
static bool Load( HMODULE module, const char* name, T& function )
{
	function = reinterpret_cast< T >( reinterpret_cast< void* >( GetProcAddress( module, name ) ) );
	return function != nullptr;
}

bool NdiLoad()
{
	static const bool loaded = [] {
		const HMODULE module = LoadNdiLibrary();
		return module && Load( module, "NDIlib_initialize", ndi::initialize ) &&
			Load( module, "NDIlib_find_create_v2", ndi::findCreate ) &&
			Load( module, "NDIlib_find_destroy", ndi::findDestroy ) &&
			Load( module, "NDIlib_find_get_current_sources", ndi::findSources ) &&
			Load( module, "NDIlib_recv_create_v3", ndi::recvCreate ) &&
			Load( module, "NDIlib_recv_destroy", ndi::recvDestroy ) &&
			Load( module, "NDIlib_recv_capture_v2", ndi::recvCapture ) &&
			Load( module, "NDIlib_recv_free_video_v2", ndi::recvFree ) && ndi::initialize();
	}();
	return loaded;
}

void* NdiFinderCreate()
{
	const ndi::FindCreate settings = { true, nullptr, nullptr };
	return ndi::findCreate( &settings );
}

void NdiFinderDestroy( void* finder )
{
	ndi::findDestroy( finder );
}

std::vector< FoundInput > ScanNdi( void* finder )
{
	uint32_t count = 0;
	const ndi::Source* sources = ndi::findSources( finder, &count );
	std::vector< FoundInput > found;
	for( uint32_t i = 0; sources && i < count; ++i )
		if( sources[ i ].name )
			found.push_back( { sources[ i ].name, sources[ i ].name } );
	return found;
}

class NdiInput : public Worker
{
public:
	using Worker::Worker;

private:
	static std::shared_ptr< VideoFrame > Copy( const ndi::Video& video )
	{
		const bool uyvy = video.fourCC == ndi::FourCC( 'U', 'Y', 'V', 'Y' );
		const bool bgra = video.fourCC == ndi::FourCC( 'B', 'G', 'R', 'A' ) || video.fourCC == ndi::FourCC( 'B', 'G', 'R', 'X' );
		const int stride = std::abs( video.stride );
		if( !video.data || ( !uyvy && !bgra ) || video.width <= 0 || video.height <= 0 || stride < video.width * ( uyvy ? 2 : 4 ) )
			return nullptr;
		auto out = std::make_shared< VideoFrame >();
		out->format = uyvy ? VideoFrame::UYVY : VideoFrame::BGRA;
		out->width = video.width;
		out->height = out->rows = video.height;
		out->stride = stride;
		out->bt601 = video.height < 720;
		out->data.assign( video.data, video.data + (size_t)stride * video.height );
		return out;
	}

	void Run() override
	{
		void* receiver = nullptr;
		std::string connected;
		for( ;; )
		{
			const std::string wanted = id();
			if( receiver && wanted != connected )
			{
				ndi::recvDestroy( receiver );
				receiver = nullptr;
			}
			if( !receiver && !wanted.empty() && NdiLoad() )
			{
				ndi::RecvCreate settings = { { wanted.c_str(), nullptr }, ndi::COLOR_UYVY_BGRA, ndi::BANDWIDTH_HIGHEST, false, "WMGZ_Layouter" };
				receiver = ndi::recvCreate( &settings );
				connected = wanted;
			}

			bool failed = false;
			std::shared_ptr< VideoFrame > received;
			if( receiver )
			{
				ndi::Video video = {};
				const int type = ndi::recvCapture( receiver, &video, nullptr, nullptr, 250 );
				if( type == ndi::FRAME_VIDEO )
				{
					received = Copy( video );
					ndi::recvFree( receiver, &video );
				}
				failed = type == ndi::FRAME_ERROR;
			}
			if( failed )
			{
				ndi::recvDestroy( receiver );
				receiver = nullptr;
			}

			std::unique_lock< std::mutex > lock( mutex );
			if( received )
				Publish( received );
			if( !receiver )
				wake.wait_for( lock, std::chrono::milliseconds( 500 ) );
			if( Idle() )
			{
				frame.reset();
				if( receiver )
				{
					//lepas koneksi di luar kunci, lalu pastikan masih tidak dipakai
					lock.unlock();
					ndi::recvDestroy( receiver );
					receiver = nullptr;
					lock.lock();
				}
				if( Idle() )
				{
					running = false;
					break;
				}
			}
		}
	}
};

LiveInput* CreateNdi( std::function< std::string() > id )
{
	return new NdiInput( std::move( id ) );
}
