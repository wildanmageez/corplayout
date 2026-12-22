#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "Worker.h"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <thread>

#define HUB_VERSION "5"

bool PinModule()
{
	static const bool pinned = [] {
		HMODULE module;
		return GetModuleHandleExW( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
								   (LPCWSTR)&PinModule, &module ) != 0;
	}();
	return pinned;
}

bool StartThread( std::function< void() > body )
{
	if( !PinModule() )
		return false;
	try
	{
		std::thread( std::move( body ) ).detach();
		return true;
	}
	catch( ... )
	{
		return false;
	}
}

void Worker::Use( bool keepOpen )
{
	std::lock_guard< std::mutex > lock( mutex );
	lastUse = Clock::now();
	keep = keepOpen;
	if( !running )
		running = StartThread( [ this ] { Run(); } );
}

bool Worker::Idle() const
{
	return !keep && Clock::now() - lastUse > std::chrono::seconds( 10 );
}

std::shared_ptr< const VideoFrame > Worker::Frame( uint64_t& out )
{
	std::lock_guard< std::mutex > lock( mutex );
	out = serial;
	if( !frame || Clock::now() - lastFrame > std::chrono::seconds( 3 ) )
		return nullptr;
	return frame;
}

void Worker::Publish( std::shared_ptr< const VideoFrame > newFrame )
{
	frame = std::move( newFrame );
	lastFrame = Clock::now();
	++serial;
}

class HubImpl : public InputHub
{
public:
	HubImpl()
	{
		for( int slot = 0; slot < SLOTS; ++slot )
		{
			cameras[ slot ] = CreateCamera( [ this, slot ] { return Lookup( INPUT_CAMERA, slot ).id; } );
			ndi[ slot ] = CreateNdi( [ this, slot ] { return Lookup( INPUT_NDI, slot ).id; } );
		}
	}

	void Touch() override
	{
		std::lock_guard< std::mutex > lock( mutex );
		lastTouch = Clock::now();
		if( !scanning )
			scanning = StartThread( [ this ] { Scan(); } );
	}

	void WaitForNames() override
	{
		std::unique_lock< std::mutex > lock( mutex );
		if( waited )
			return;
		waited = true;
		wake.wait_for( lock, std::chrono::seconds( 1 ), [ this ] { return scanned; } );
	}

	uint64_t NamesVersion() override { return version; }
	std::string Name( InputKind kind, int slot ) override { return Lookup( kind, slot ).name; }
	bool NdiAvailable() override { return ndiAvailable; }
	LiveInput& Live( InputKind kind, int slot ) override { return kind == INPUT_NDI ? *ndi[ slot ] : *cameras[ slot ]; }

	void PutLayout( const void* owner, const LayoutState& state ) override
	{
		std::lock_guard< std::mutex > lock( mutex );
		//simpan milik dua clip terakhir, karena clip lama dan baru bisa tampil bersamaan
		Layout& target = layouts[ 0 ].owner == owner ? layouts[ 0 ] : layouts[ 1 ].owner == owner ? layouts[ 1 ] :
			layouts[ 0 ].time < layouts[ 1 ].time ? layouts[ 0 ] : layouts[ 1 ];
		target = { owner, Clock::now(), state };
	}

	bool GetLayout( const void* owner, LayoutState& state ) override
	{
		std::lock_guard< std::mutex > lock( mutex );
		const Layout* best = nullptr;
		for( const Layout& layout : layouts )
			if( layout.owner && layout.owner != owner && Clock::now() - layout.time < std::chrono::milliseconds( 500 ) &&
				( !best || layout.time > best->time ) )
				best = &layout;
		if( best )
			state = best->state;
		return best != nullptr;
	}

	void PutLayer( const void* owner, int slot, const LayerImage& image, bool started ) override
	{
		std::lock_guard< std::mutex > lock( mutex );
		auto found = std::find_if( layers.begin(), layers.end(), [ & ]( const Layer& layer ) { return layer.owner == owner; } );
		if( found == layers.end() )
		{
			layers.push_back( Layer() );
			found = layers.end() - 1;
			started = true;
		}
		const auto now = Clock::now();
		*found = { owner, slot, now, started ? now : found->start, image };
	}

	void RemoveLayer( const void* owner ) override
	{
		std::lock_guard< std::mutex > lock( mutex );
		layers.erase( std::remove_if( layers.begin(), layers.end(), [ & ]( const Layer& layer ) { return layer.owner == owner; } ), layers.end() );
	}

	bool GetLayer( int slot, LayerImage& image ) override { return NewestLayer( nullptr, slot, image ); }
	bool GetPreviousLayer( const void* owner, int slot, LayerImage& image ) override { return NewestLayer( owner, slot, image ); }

private:
	struct Layer
	{
		const void* owner = nullptr;
		int slot = 0;
		Clock::time_point time, start;
		LayerImage image;
	};
	struct Layout
	{
		const void* owner = nullptr;
		Clock::time_point time;
		LayoutState state;
	};

	bool NewestLayer( const void* except, int slot, LayerImage& image )
	{
		std::lock_guard< std::mutex > lock( mutex );
		const Layer* best = nullptr;
		for( const Layer& layer : layers )
			if( layer.owner != except && layer.slot == slot && Clock::now() - layer.time < std::chrono::milliseconds( 500 ) &&
				( !best || layer.start > best->start ) )
				best = &layer;
		if( best )
			image = best->image;
		return best != nullptr;
	}

	FoundInput Lookup( InputKind kind, int slot )
	{
		std::lock_guard< std::mutex > lock( mutex );
		return slot < (int)known[ kind ].size() ? known[ kind ][ slot ] : FoundInput();
	}

	//Nomor slot tetap selama Resolume terbuka: yang baru selalu ditambahkan di belakang
	void Merge( InputKind kind, std::vector< FoundInput > found )
	{
		std::sort( found.begin(), found.end(), []( const FoundInput& a, const FoundInput& b ) { return a.id < b.id; } );
		std::lock_guard< std::mutex > lock( mutex );
		for( const FoundInput& input : found )
		{
			auto same = [ & ]( const FoundInput& other ) { return other.id == input.id; };
			if( std::any_of( known[ kind ].begin(), known[ kind ].end(), same ) )
				continue;
			if( known[ kind ].size() >= (size_t)SLOTS )
			{
				//penuh: pakai slot yang sumbernya sudah tidak ada
				auto gone = std::find_if( known[ kind ].begin(), known[ kind ].end(), [ & ]( const FoundInput& old ) {
					return std::none_of( found.begin(), found.end(), [ & ]( const FoundInput& f ) { return f.id == old.id; } );
				} );
				if( gone == known[ kind ].end() || kind == INPUT_CAMERA )
					continue;
				*gone = input;
			}
			else
				known[ kind ].push_back( input );
			++version;
		}
	}

	void Scan()
	{
		const bool media = StartMedia();
		void* finder = nullptr;
		for( ;; )
		{
			if( media )
				Merge( INPUT_CAMERA, ScanCameras() );
			Merge( INPUT_SPOUT, ScanSpout() );
			{
				std::lock_guard< std::mutex > lock( mutex );
				scanned = true;
			}
			wake.notify_all();

			if( !finder && NdiLoad() )
			{
				ndiAvailable = true;
				finder = NdiFinderCreate();
			}
			if( finder )
				Merge( INPUT_NDI, ScanNdi( finder ) );

			std::this_thread::sleep_for( std::chrono::seconds( 2 ) );
			std::lock_guard< std::mutex > lock( mutex );
			if( Clock::now() - lastTouch > std::chrono::seconds( 10 ) )
			{
				scanning = false;
				break;
			}
		}
		if( finder )
			NdiFinderDestroy( finder );
		StopMedia( media );
	}

	std::mutex mutex;
	std::condition_variable wake;
	bool scanning = false, scanned = false, waited = false;
	Clock::time_point lastTouch;
	std::vector< FoundInput > known[ NUM_KINDS ];
	std::atomic< uint64_t > version{ 1 };
	std::atomic< bool > ndiAvailable{ false };
	LiveInput* cameras[ SLOTS ];
	LiveInput* ndi[ SLOTS ];
	Layout layouts[ 2 ];
	std::vector< Layer > layers;
};

//DLL pertama yang dimuat membuat hub dan membagikan alamatnya ke DLL satunya.
//Hub dan DLL pemiliknya sengaja tidak pernah dilepas.
static InputHub* FindOrCreateHub()
{
	const std::wstring suffix = L"CorpLayoutHub" HUB_VERSION L"-" + std::to_wstring( GetCurrentProcessId() );
	const HANDLE lock = CreateMutexW( nullptr, FALSE, ( L"Local\\Lock" + suffix ).c_str() );
	if( lock )
		WaitForSingleObject( lock, 5000 );

	InputHub* hub = nullptr;
	const HANDLE mapping = CreateFileMappingW( INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof( void* ), ( L"Local\\" + suffix ).c_str() );
	InputHub** shared = mapping ? (InputHub**)MapViewOfFile( mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof( void* ) ) : nullptr;
	if( shared && *shared )
		hub = *shared;
	else
	{
		hub = new HubImpl;
		if( shared && PinModule() )
			*shared = hub;
	}
	if( lock )
	{
		ReleaseMutex( lock );
		CloseHandle( lock );
	}
	return hub;
}

InputHub& InputHub::Get()
{
	static InputHub* const hub = FindOrCreateHub();
	return *hub;
}
