//Halaman web dirender WebView2 di luar layar, ditangkap lewat Windows.Graphics.Capture, lalu dibagikan ke plugin.
//Tiap halaman punya satu thread berisi browser, tangkapan gambar, dan jendela kontrol.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <shlobj.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dispatcherqueue.h>
#include <unknwn.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.UI.Composition.h>
#include <WebView2.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include "WebPage.h"

using winrt::check_hresult;
using winrt::com_ptr;
namespace capture = winrt::Windows::Graphics::Capture;
namespace composition = winrt::Windows::UI::Composition;
namespace directx = winrt::Windows::Graphics::DirectX;
using Clock = std::chrono::steady_clock;

extern "C" HRESULT __stdcall CreateDirect3D11DeviceFromDXGIDevice( IDXGIDevice* dxgiDevice, IInspectable** graphicsDevice );

static const GUID ID_DXGI_ACCESS = { 0xA9B3D012, 0x3DF2, 0x4EE3, { 0xB8, 0xD1, 0x86, 0x95, 0xF4, 0x57, 0xD3, 0xC1 } };
struct DxgiAccess : IUnknown//IDirect3DDxgiInterfaceAccess
{
	virtual HRESULT STDMETHODCALLTYPE GetInterface( REFIID id, void** object ) = 0;
};

//----------------------------------------------------------------- alat bantu

static std::wstring ToWide( const std::string& text )
{
	const int size = MultiByteToWideChar( CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0 );
	std::wstring out( size, L'\0' );
	if( size > 0 )
		MultiByteToWideChar( CP_UTF8, 0, text.data(), (int)text.size(), &out[ 0 ], size );
	return out;
}

static std::string ToUtf8( const std::wstring& text )
{
	const int size = WideCharToMultiByte( CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0, nullptr, nullptr );
	std::string out( size, '\0' );
	if( size > 0 )
		WideCharToMultiByte( CP_UTF8, 0, text.data(), (int)text.size(), &out[ 0 ], size, nullptr, nullptr );
	return out;
}

static std::wstring TakeString( wchar_t* text )
{
	const std::wstring out = text ? text : L"";
	CoTaskMemFree( text );
	return out;
}

//tanpa koma desimal, yang bisa muncul tergantung bahasa Windows
static std::wstring Number( float value )
{
	return L"( " + std::to_wstring( std::lround( value * 100000.0f ) ) + L" / 100000 )";
}

static std::string Hex( HRESULT hr )
{
	char text[ 16 ];
	snprintf( text, sizeof( text ), "0x%08lX", (unsigned long)hr );
	return text;
}

static HMODULE ThisModule()
{
	//DLL tidak boleh dilepas selama masih ada thread
	static const HMODULE module = [] {
		HMODULE found = nullptr;
		GetModuleHandleExW( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCWSTR)&ThisModule, &found );
		return found;
	}();
	return module;
}

//%LOCALAPPDATA%\WMGZWeb\, kosong kalau tidak bisa dibuat
static std::wstring DataFolder()
{
	wchar_t* base = nullptr;
	std::wstring folder;
	if( SUCCEEDED( SHGetKnownFolderPath( FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &base ) ) )
	{
		folder = std::wstring( base ) + L"\\WMGZWeb";
		if( !CreateDirectoryW( folder.c_str(), nullptr ) && GetLastError() != ERROR_ALREADY_EXISTS )
			folder.clear();
		else
			folder += L"\\";
	}
	CoTaskMemFree( base );
	return folder;
}

void WebLog( const std::string& text )
{
	static std::mutex mutex;
	std::lock_guard< std::mutex > lock( mutex );
	static const std::wstring path = DataFolder() + L"log.txt";
	static bool first = true;
	WIN32_FILE_ATTRIBUTE_DATA info = {};
	const bool large = first && GetFileAttributesExW( path.c_str(), GetFileExInfoStandard, &info ) && info.nFileSizeLow > 200000;
	first = false;
	const HANDLE file = CreateFileW( path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, large ? CREATE_ALWAYS : OPEN_ALWAYS, 0, nullptr );
	if( file == INVALID_HANDLE_VALUE )
		return;
	SYSTEMTIME t;
	GetLocalTime( &t );
	char time[ 48 ];
	snprintf( time, sizeof( time ), "%04d-%02d-%02d %02d:%02d:%02d ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond );
	const std::string line = time + text + "\r\n";
	DWORD written;
	WriteFile( file, line.data(), (DWORD)line.size(), &written, nullptr );
	CloseHandle( file );
}

//Loader resmi WebView2 ditanam di DLL ini, dan disalin keluar sekali supaya bisa dimuat Windows
struct Loader
{
	decltype( &::CreateCoreWebView2EnvironmentWithOptions ) create = nullptr;
	decltype( &::GetAvailableCoreWebView2BrowserVersionString ) version = nullptr;

	static const Loader& Get()
	{
		static const Loader loader;
		return loader;
	}

private:
	Loader()
	{
		const HRSRC found = FindResourceW( ThisModule(), L"WEBVIEW2LOADER", (LPCWSTR)RT_RCDATA );
		const HGLOBAL loaded = found ? LoadResource( ThisModule(), found ) : nullptr;
		const char* const bytes = loaded ? (const char*)LockResource( loaded ) : nullptr;
		const DWORD size = found ? SizeofResource( ThisModule(), found ) : 0;
		const std::wstring folder = DataFolder();
		if( !bytes || size == 0 || folder.empty() )
			return;
		const std::wstring path = folder + L"WebView2Loader-" WEBVIEW2_VERSION L".dll";
		if( !Same( path, bytes, size ) )
		{
			const std::wstring temp = path + L"." + std::to_wstring( GetCurrentProcessId() );
			const HANDLE file = CreateFileW( temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr );
			if( file == INVALID_HANDLE_VALUE )
				return;
			DWORD written = 0;
			const bool ok = WriteFile( file, bytes, size, &written, nullptr ) && written == size;
			CloseHandle( file );
			if( !ok || !MoveFileExW( temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING ) )
				DeleteFileW( temp.c_str() );
			if( !Same( path, bytes, size ) )
				return;
		}
		if( const HMODULE module = LoadLibraryW( path.c_str() ) )
		{
			create = (decltype( create ))(void*)GetProcAddress( module, "CreateCoreWebView2EnvironmentWithOptions" );
			version = (decltype( version ))(void*)GetProcAddress( module, "GetAvailableCoreWebView2BrowserVersionString" );
		}
	}

	static bool Same( const std::wstring& path, const char* bytes, DWORD size )
	{
		const HANDLE file = CreateFileW( path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr );
		if( file == INVALID_HANDLE_VALUE )
			return false;
		std::vector< char > disk( (size_t)size + 1 );
		DWORD got = 0;
		const bool ok = ReadFile( file, disk.data(), size + 1, &got, nullptr ) && got == size && std::equal( bytes, bytes + size, disk.begin() );
		CloseHandle( file );
		return ok;
	}
};

//Objek COM kecil untuk satu interface
template< class I >
struct ComObject : I
{
	virtual ~ComObject() = default;
	ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
	ULONG STDMETHODCALLTYPE Release() override
	{
		const ULONG left = --references;
		if( left == 0 )
			delete this;
		return left;
	}
	HRESULT STDMETHODCALLTYPE QueryInterface( REFIID id, void** object ) override
	{
		if( !object )
			return E_POINTER;
		*object = nullptr;
		if( id != __uuidof( I ) && id != __uuidof( IUnknown ) )
			return E_NOINTERFACE;
		*object = static_cast< I* >( this );
		AddRef();
		return S_OK;
	}

private:
	std::atomic< ULONG > references{ 0 };
};

template< class I, class... A >
struct Handler : ComObject< I >
{
	explicit Handler( std::function< void( A... ) > body ) : body( std::move( body ) ) {}
	HRESULT STDMETHODCALLTYPE Invoke( A... args ) override
	{
		try
		{
			body( args... );
			return S_OK;
		}
		catch( ... )
		{
			const HRESULT hr = winrt::to_hresult();
			WebLog( "kesalahan di event browser " + Hex( hr ) );
			return hr;
		}
	}
	const std::function< void( A... ) > body;
};

template< class I, class... A >
struct Event
{
	static com_ptr< I > Make( std::function< void( A... ) > body )
	{
		com_ptr< I > out;
		out.copy_from( new Handler< I, A... >( std::move( body ) ) );
		return out;
	}
};

struct BrowserOptions : ComObject< ICoreWebView2EnvironmentOptions >
{
	static HRESULT Copy( const wchar_t* text, LPWSTR* value )
	{
		if( !value )
			return E_POINTER;
		const size_t bytes = ( wcslen( text ) + 1 ) * sizeof( wchar_t );
		*value = (LPWSTR)CoTaskMemAlloc( bytes );
		if( !*value )
			return E_OUTOFMEMORY;
		memcpy( *value, text, bytes );
		return S_OK;
	}
	//harus sama untuk semua halaman, karena browsernya dipakai bersama
	HRESULT STDMETHODCALLTYPE get_AdditionalBrowserArguments( LPWSTR* value ) override
	{
		return Copy( L"--autoplay-policy=no-user-gesture-required --disable-features=CalculateNativeWinOcclusion "
					 L"--disable-backgrounding-occluded-windows --disable-renderer-backgrounding --disable-background-timer-throttling",
					 value );
	}
	HRESULT STDMETHODCALLTYPE get_Language( LPWSTR* value ) override { return Copy( L"", value ); }
	HRESULT STDMETHODCALLTYPE get_TargetCompatibleBrowserVersion( LPWSTR* value ) override { return Copy( L"100.0.1185.36", value ); }
	HRESULT STDMETHODCALLTYPE get_AllowSingleSignOnUsingOSPrimaryAccount( BOOL* value ) override
	{
		if( !value )
			return E_POINTER;
		*value = FALSE;
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE put_AdditionalBrowserArguments( LPCWSTR ) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE put_Language( LPCWSTR ) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE put_TargetCompatibleBrowserVersion( LPCWSTR ) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE put_AllowSingleSignOnUsingOSPrimaryAccount( BOOL ) override { return E_NOTIMPL; }
};

//"contoh.com" jadi "https://contoh.com", alamat lokal jadi http, dan file di komputer jadi file:///
static std::wstring CompleteLink( std::wstring link )
{
	const wchar_t* const space = L" \t\r\n\"";
	const size_t begin = link.find_first_not_of( space );
	if( begin == std::wstring::npos )
		return L"";
	link = link.substr( begin, link.find_last_not_of( space ) - begin + 1 );
	if( link.size() > 2 && iswalpha( link[ 0 ] ) && link[ 1 ] == L':' && ( link[ 2 ] == L'\\' || link[ 2 ] == L'/' ) )
	{
		std::wstring out = L"file:///";
		for( wchar_t c : link )
			if( c == L'%' )
				out += L"%25";
			else if( c == L'#' )
				out += L"%23";
			else
				out += c == L'\\' ? L'/' : c;
		return out;
	}
	if( link.find( L"://" ) != std::wstring::npos || link.rfind( L"about:", 0 ) == 0 || link.rfind( L"data:", 0 ) == 0 )
		return link;
	for( const wchar_t* local : { L"localhost", L"127.", L"192.168.", L"10." } )
		if( link.rfind( local, 0 ) == 0 )
			return L"http://" + link;
	return L"https://" + link;
}

//halaman biasa di-scroll lewat dokumennya, aplikasi web lewat kotak terbesar yang bisa di-scroll
static const wchar_t FIND_SCROLLER[] = LR"(
const root = document.scrollingElement || document.documentElement;
let box = root;
if( root.scrollHeight <= root.clientHeight + 1 )
{
	let best = 0;
	for( const e of document.querySelectorAll( '*' ) )
	{
		const area = e.clientWidth * e.clientHeight;
		if( area > best && e.scrollHeight > e.clientHeight + 1 && /auto|scroll|overlay/.test( getComputedStyle( e ).overflowY ) )
		{
			best = area;
			box = e;
		}
	}
}
)";

enum Command : int { COMMAND_BACK = 100, COMMAND_FORWARD, COMMAND_RELOAD, COMMAND_ADDRESS };
static const UINT RUN_TASKS = WM_APP + 1;
static const UINT_PTR TICK = 1, LINK_TIMER = 2, SIZE_TIMER = 3;

//------------------------------------------------------------------ halaman

class Page final : public WebPage, public std::enable_shared_from_this< Page >
{
public:
	bool Start()
	{
		if( !ThisModule() )
			return false;
		try
		{
			std::thread( [ self = shared_from_this() ] { self->Run(); } ).detach();
			return true;
		}
		catch( ... )
		{
			return false;
		}
	}
	void Fail( const std::string& text )
	{
		std::lock_guard< std::mutex > lock( mutex );
		state = FAILED;
		error = text;
	}

	void Close() override
	{
		closing = true;
		Post( [] {} );
	}
	void SetLink( const std::string& link ) override
	{
		//Resolume bisa mengirim teks per huruf, jadi ditunggu sampai selesai diketik
		Post( [ this, link ] {
			home = CompleteLink( ToWide( link ) );
			SetTimer( window, LINK_TIMER, started ? 700 : 50, nullptr );
			started = true;
		} );
	}
	void Home() override
	{
		Post( [ this ] { Open( home ); } );
	}
	void Reload() override
	{
		Post( [ this ] {
			if( view )
				view->Reload();
			else if( !starting )
				restart = true;
		} );
	}
	void Back() override
	{
		Post( [ this ] { if( view ) view->GoBack(); } );
	}
	void Forward() override
	{
		Post( [ this ] { if( view ) view->GoForward(); } );
	}
	void ScrollTo( float position ) override
	{
		scrollGoal = position;
		Post( [ this ] { SendScroll(); } );
	}
	void ScrollBy( float screens ) override
	{
		Post( [ this, screens ] {
			Script( L"box.scrollBy( { top: box.clientHeight * " + Number( screens ) + L", behavior: 'smooth' } );", nullptr );
		} );
	}
	void SetSize( int newWidth, int newHeight ) override
	{
		Post( [ this, newWidth, newHeight ] {
			if( newWidth == goalWidth && newHeight == goalHeight )
				return;
			goalWidth = newWidth;
			goalHeight = newHeight;
			SetTimer( window, SIZE_TIMER, view ? 250 : 1, nullptr );
		} );
	}
	void SetMuted( bool mute ) override
	{
		Post( [ this, mute ] {
			muted = mute;
			ApplyMute();
		} );
	}
	void ShowControl() override
	{
		Post( [ this ] {
			ShowWindow( window, IsIconic( window ) ? SW_RESTORE : SW_SHOW );
			SetForegroundWindow( window );
			Layout();
		} );
	}

	void Touch() override { lastUse = Clock::now().time_since_epoch().count(); }
	State Status( std::string& text ) override
	{
		std::lock_guard< std::mutex > lock( mutex );
		text = error;
		return state;
	}
	WebCursor Cursor() override
	{
		std::lock_guard< std::mutex > lock( mutex );
		return cursor;
	}

	WebFrame BeginFrame() override
	{
		std::lock_guard< std::mutex > lock( mutex );
		WebFrame out;
		if( ready < 0 )
			return out;
		reading = ready;
		const Slot& slot = slots[ ready ];
		out.serial = serial;
		out.slot = ready;
		out.width = slot.width;
		out.height = slot.height;
		out.texture = slot.texture.get();
		out.device = slot.device.get();
		out.image = image;
		return out;
	}
	void EndFrame() override
	{
		std::lock_guard< std::mutex > lock( mutex );
		reading = -1;
	}
	void UseMemory( bool memory ) override { useMemory = memory; }

private:
	struct Slot
	{
		com_ptr< ID3D11Device > device;
		com_ptr< ID3D11Texture2D > texture;
		int width = 0, height = 0;
	};

	void Post( std::function< void() > task )
	{
		std::lock_guard< std::mutex > lock( taskMutex );
		tasks.push_back( std::move( task ) );
		if( window )
			PostMessageW( window, RUN_TASKS, 0, 0 );
	}

	void RunTasks()
	{
		std::deque< std::function< void() > > now;
		{
			std::lock_guard< std::mutex > lock( taskMutex );
			now.swap( tasks );
		}
		for( auto& task : now )
			task();
	}

	void SetState( State newState, const std::string& text = "" )
	{
		std::lock_guard< std::mutex > lock( mutex );
		state = newState;
		error = text;
	}

	//------------------------------------------------------------- thread

	void Run()
	{
		bool apartment = false;
		try
		{
			winrt::init_apartment( winrt::apartment_type::single_threaded );
			apartment = true;
			RunLoop();
		}
		catch( ... )
		{
			WebLog( "thread halaman berhenti " + Hex( winrt::to_hresult() ) );
			Fail( "Browser gagal" );
		}
		StopBrowser();
		HWND old;
		{
			std::lock_guard< std::mutex > lock( taskMutex );
			old = window;
			window = nullptr;
			tasks.clear();
		}
		if( old )
		{
			SetWindowLongPtrW( old, GWLP_USERDATA, 0 );
			if( viewWindow )
				SetWindowLongPtrW( viewWindow, GWLP_USERDATA, 0 );
			DestroyWindow( old );
		}
		{
			std::lock_guard< std::mutex > lock( mutex );
			for( Slot& slot : slots )
				slot = Slot();
			ready = -1;
			image.reset();
		}
		swapChain = nullptr;
		if( queue )
		{
			//antrean dimatikan secara asinkron, jadi pesannya diberi waktu sebentar
			queue->ShutdownQueueAsync( nullptr );
			queue = nullptr;
			const auto until = Clock::now() + std::chrono::milliseconds( 200 );
			MSG msg;
			while( Clock::now() < until )
			{
				while( PeekMessageW( &msg, nullptr, 0, 0, PM_REMOVE ) )
					DispatchMessageW( &msg );
				Sleep( 10 );
			}
		}
		(void)apartment;//COM dilepas sendiri saat thread selesai
	}

	void RunLoop()
	{
		using SetDpi = DPI_AWARENESS_CONTEXT( WINAPI* )( DPI_AWARENESS_CONTEXT );
		if( const auto setDpi = (SetDpi)(void*)GetProcAddress( GetModuleHandleW( L"user32.dll" ), "SetThreadDpiAwarenessContext" ) )
			setDpi( DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 );
		CreateControl();
		SetTimer( window, TICK, 250, nullptr );
		RunTasks();
		restart = true;
		MSG msg;
		while( !closing )
		{
			if( restart )
			{
				restart = false;
				StopBrowser();
				StartBrowser();
			}
			if( GetMessageW( &msg, nullptr, 0, 0 ) <= 0 )
				break;
			if( msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN && msg.hwnd == address )
			{
				wchar_t text[ 4096 ];
				GetWindowTextW( address, text, 4096 );
				Open( CompleteLink( text ) );
				FocusPage();
				continue;
			}
			TranslateMessage( &msg );
			DispatchMessageW( &msg );
		}
	}

	//------------------------------------------------------------ browser

	void StartBrowser()
	{
		lastStart = Clock::now();
		SetState( LOADING );
		std::string stage = "loader", text = "Browser gagal";
		try
		{
			const Loader& loader = Loader::Get();
			if( !loader.create || !loader.version )
				winrt::throw_hresult( E_FAIL );
			wchar_t* found = nullptr;
			const HRESULT hasBrowser = loader.version( nullptr, &found );
			const std::wstring version = TakeString( found );
			if( FAILED( hasBrowser ) || version.empty() )
			{
				WebLog( "WebView2 Runtime tidak ada " + Hex( hasBrowser ) );
				SetState( FAILED, "Edge tidak ada" );
				return;
			}
			WebLog( "mulai, WebView2 " + ToUtf8( version ) );

			stage = "capture";
			text = "Windows lama";
			if( !capture::GraphicsCaptureSession::IsSupported() )
				winrt::throw_hresult( E_NOTIMPL );
			stage = "composition";
			if( !queue )
				CreateQueue();
			composition::Compositor compositor;
			root = compositor.CreateContainerVisual();
			webVisual = compositor.CreateContainerVisual();
			webVisual.RelativeSizeAdjustment( { 1.0f, 1.0f } );
			root.Children().InsertAtTop( webVisual );
			text = "Browser gagal";
			stage = "direct3d";
			CreateDevice();

			stage = "environment";
			starting = true;
			const unsigned int session = ++sessionId;
			com_ptr< ICoreWebView2EnvironmentOptions > options;
			options.copy_from( new BrowserOptions );
			const std::wstring folder = DataFolder() + L"Profile";
			check_hresult( loader.create( nullptr, folder.c_str(), options.get(),
				Event< ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, HRESULT, ICoreWebView2Environment* >::Make(
					[ this, session ]( HRESULT hr, ICoreWebView2Environment* environment ) {
						if( session == sessionId )
							Step( "environment", hr, [ & ] { CreateController( session, environment ); } );
					} ).get() ) );
		}
		catch( ... )
		{
			starting = false;
			WebLog( "gagal di tahap " + stage + " " + Hex( winrt::to_hresult() ) );
			SetState( FAILED, text );
		}
	}

	void Step( const char* stage, HRESULT hr, const std::function< void() >& next )
	{
		try
		{
			check_hresult( hr );
			next();
		}
		catch( ... )
		{
			starting = false;
			WebLog( std::string( "gagal di tahap " ) + stage + " " + Hex( winrt::to_hresult() ) );
			SetState( FAILED, "Browser gagal" );
		}
	}

	void CreateController( unsigned int session, ICoreWebView2Environment* environment )
	{
		com_ptr< ICoreWebView2Environment3 > environment3;
		check_hresult( environment->QueryInterface( __uuidof( ICoreWebView2Environment3 ), environment3.put_void() ) );
		check_hresult( environment3->CreateCoreWebView2CompositionController( window,
			Event< ICoreWebView2CreateCoreWebView2CompositionControllerCompletedHandler, HRESULT, ICoreWebView2CompositionController* >::Make(
				[ this, session ]( HRESULT hr, ICoreWebView2CompositionController* created ) {
					if( session != sessionId )
					{
						com_ptr< ICoreWebView2Controller > late;
						if( created && SUCCEEDED( created->QueryInterface( __uuidof( ICoreWebView2Controller ), late.put_void() ) ) )
							late->Close();
						return;
					}
					Step( "controller", hr, [ & ] { Setup( created ); } );
				} ).get() ) );
	}

	void Setup( ICoreWebView2CompositionController* created )
	{
		input.copy_from( created );
		check_hresult( created->QueryInterface( __uuidof( ICoreWebView2Controller ), controller.put_void() ) );
		com_ptr< ICoreWebView2 > newView;
		check_hresult( controller->get_CoreWebView2( newView.put() ) );

		//ukuran halaman dihitung dalam piksel asli, tidak ikut skala layar Windows
		com_ptr< ICoreWebView2Controller3 > scale;
		if( SUCCEEDED( controller->QueryInterface( __uuidof( ICoreWebView2Controller3 ), scale.put_void() ) ) )
		{
			scale->put_BoundsMode( COREWEBVIEW2_BOUNDS_MODE_USE_RAW_PIXELS );
			scale->put_ShouldDetectMonitorScaleChanges( FALSE );
			scale->put_RasterizationScale( 1.0 );
		}
		com_ptr< ICoreWebView2Settings > settings;
		if( SUCCEEDED( newView->get_Settings( settings.put() ) ) )
		{
			settings->put_IsStatusBarEnabled( FALSE );
			settings->put_AreDefaultContextMenusEnabled( FALSE );
		}
		width = goalWidth;
		height = goalHeight;
		root.Size( { (float)width, (float)height } );
		check_hresult( controller->put_Bounds( RECT{ 0, 0, width, height } ) );
		check_hresult( input->put_RootVisualTarget( winrt::get_unknown( webVisual ) ) );
		check_hresult( controller->put_IsVisible( TRUE ) );
		AddEvents( newView.get() );
		view = newView;
		starting = false;
		quiet = -1;
		ApplyMute();
		StartCapture();
		WebLog( "browser siap, halaman " + std::to_string( width ) + "x" + std::to_string( height ) );
		Open( current.empty() ? home : current );
	}

	void AddEvents( ICoreWebView2* target )
	{
		EventRegistrationToken token;//event ikut mati saat browser ditutup
		target->add_NavigationStarting( Event< ICoreWebView2NavigationStartingEventHandler, ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* >::Make(
			[ this ]( ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* ) { SetState( LOADING ); } ).get(), &token );
		target->add_NavigationCompleted( Event< ICoreWebView2NavigationCompletedEventHandler, ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* >::Make(
			[ this ]( ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* args ) { Loaded( args ); } ).get(), &token );
		target->add_SourceChanged( Event< ICoreWebView2SourceChangedEventHandler, ICoreWebView2*, ICoreWebView2SourceChangedEventArgs* >::Make(
			[ this ]( ICoreWebView2* sender, ICoreWebView2SourceChangedEventArgs* ) {
				wchar_t* text = nullptr;
				sender->get_Source( &text );
				current = TakeString( text );
				if( GetFocus() != address )
					SetWindowTextW( address, current.c_str() );
			} ).get(), &token );
		target->add_DocumentTitleChanged( Event< ICoreWebView2DocumentTitleChangedEventHandler, ICoreWebView2*, IUnknown* >::Make(
			[ this ]( ICoreWebView2* sender, IUnknown* ) {
				wchar_t* text = nullptr;
				sender->get_DocumentTitle( &text );
				SetWindowTextW( window, ( L"WMGZ_Web - " + TakeString( text ) ).c_str() );
			} ).get(), &token );
		target->add_HistoryChanged( Event< ICoreWebView2HistoryChangedEventHandler, ICoreWebView2*, IUnknown* >::Make(
			[ this ]( ICoreWebView2* sender, IUnknown* ) {
				BOOL back = FALSE, forward = FALSE;
				sender->get_CanGoBack( &back );
				sender->get_CanGoForward( &forward );
				EnableWindow( backButton, back );
				EnableWindow( forwardButton, forward );
			} ).get(), &token );
		//tab baru dibuka di halaman yang sama. Jendela kecil seperti login tetap jadi jendela sendiri.
		target->add_NewWindowRequested( Event< ICoreWebView2NewWindowRequestedEventHandler, ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* >::Make(
			[]( ICoreWebView2* sender, ICoreWebView2NewWindowRequestedEventArgs* args ) {
				com_ptr< ICoreWebView2WindowFeatures > features;
				BOOL popup = FALSE;
				if( SUCCEEDED( args->get_WindowFeatures( features.put() ) ) && features )
					features->get_HasSize( &popup );
				if( popup )
					return;
				wchar_t* text = nullptr;
				args->get_Uri( &text );
				args->put_Handled( TRUE );
				sender->Navigate( TakeString( text ).c_str() );
			} ).get(), &token );
		target->add_ProcessFailed( Event< ICoreWebView2ProcessFailedEventHandler, ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* >::Make(
			[ this ]( ICoreWebView2* sender, ICoreWebView2ProcessFailedEventArgs* args ) {
				COREWEBVIEW2_PROCESS_FAILED_KIND kind = COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED;
				args->get_ProcessFailedKind( &kind );
				WebLog( "proses browser berhenti, jenis " + std::to_string( (int)kind ) );
				if( kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED )
					broken = true;//dimulai ulang dari Tick, di luar event ini
				else if( kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED )
					sender->Reload();
			} ).get(), &token );
		input->add_CursorChanged( Event< ICoreWebView2CursorChangedEventHandler, ICoreWebView2CompositionController*, IUnknown* >::Make(
			[ this ]( ICoreWebView2CompositionController* sender, IUnknown* ) {
				sender->get_Cursor( &pointer );
				if( mouseInside )
					SetCursor( pointer );
			} ).get(), &token );
	}

	void Loaded( ICoreWebView2NavigationCompletedEventArgs* args )
	{
		BOOL success = FALSE;
		COREWEBVIEW2_WEB_ERROR_STATUS status = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
		args->get_IsSuccess( &success );
		args->get_WebErrorStatus( &status );
		if( !success )
			WebLog( "halaman gagal dimuat, kode " + std::to_string( (int)status ) );
		switch( success ? COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN : status )
		{
		case COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN://termasuk halaman 404, yang tetap punya isi
		case COREWEBVIEW2_WEB_ERROR_STATUS_OPERATION_CANCELED:
			SetState( READY );
			break;
		case COREWEBVIEW2_WEB_ERROR_STATUS_HOST_NAME_NOT_RESOLVED:
			SetState( FAILED, "Cek link/net" );
			break;
		case COREWEBVIEW2_WEB_ERROR_STATUS_DISCONNECTED:
		case COREWEBVIEW2_WEB_ERROR_STATUS_CANNOT_CONNECT:
		case COREWEBVIEW2_WEB_ERROR_STATUS_TIMEOUT:
		case COREWEBVIEW2_WEB_ERROR_STATUS_CONNECTION_ABORTED:
		case COREWEBVIEW2_WEB_ERROR_STATUS_CONNECTION_RESET:
		case COREWEBVIEW2_WEB_ERROR_STATUS_SERVER_UNREACHABLE:
			SetState( FAILED, "Tak tersambung" );
			break;
		default:
			SetState( FAILED, "Gagal memuat" );
		}
	}

	void Open( const std::wstring& link )
	{
		current = link;
		if( !view )
			return;
		const HRESULT hr = view->Navigate( link.empty() ? L"about:blank" : link.c_str() );
		if( FAILED( hr ) )
		{
			WebLog( "link ditolak " + Hex( hr ) );
			SetState( FAILED, "Link salah" );
		}
	}

	bool Script( const std::wstring& code, std::function< void( HRESULT, LPCWSTR ) > done )
	{
		if( !view )
			return false;
		const std::wstring full = L"(()=>{" + std::wstring( FIND_SCROLLER ) + code + L"})()";
		com_ptr< ICoreWebView2ExecuteScriptCompletedHandler > handler;
		if( done )
			handler = Event< ICoreWebView2ExecuteScriptCompletedHandler, HRESULT, LPCWSTR >::Make( std::move( done ) );
		return SUCCEEDED( view->ExecuteScript( full.c_str(), handler.get() ) );
	}

	//slider bisa berubah puluhan kali per detik, jadi yang dikirim hanya posisi terbaru
	void SendScroll()
	{
		const float goal = scrollGoal;
		if( scrolling || goal == scrollSent )
			return;
		const unsigned int session = sessionId;
		scrolling = Script( L"box.scrollTo( { top: ( box.scrollHeight - box.clientHeight ) * " + Number( goal ) + L", behavior: 'instant' } );",
							[ this, session ]( HRESULT, LPCWSTR ) {
								if( session != sessionId )
									return;
								scrolling = false;
								SendScroll();
							} );
		if( scrolling )
			scrollSent = goal;
	}

	//clip yang tidak tampil tidak boleh bersuara
	void ApplyMute()
	{
		const Clock::duration last( lastUse.load() );
		const bool active = Clock::now().time_since_epoch() - last < std::chrono::seconds( 1 );
		const int now = muted || !active;
		if( !view || now == quiet )
			return;
		com_ptr< ICoreWebView2_8 > sound;
		if( SUCCEEDED( view->QueryInterface( __uuidof( ICoreWebView2_8 ), sound.put_void() ) ) && SUCCEEDED( sound->put_IsMuted( now ) ) )
			quiet = now;
	}

	void StopBrowser()
	{
		++sessionId;
		starting = scrolling = broken = false;
		StopCapture();
		if( controller )
			controller->Close();
		view = nullptr;
		controller = nullptr;
		input = nullptr;
		root = nullptr;
		webVisual = nullptr;
		captureDevice = nullptr;
		pointer = nullptr;
	}

	void Tick()
	{
		ApplyMute();
		if( device && FAILED( device->GetDeviceRemovedReason() ) )
		{
			WebLog( "kartu grafis direset" );
			device = nullptr;
			broken = true;
		}
		if( broken && Clock::now() - lastStart > std::chrono::seconds( 3 ) )
			restart = true;
		const auto now = Clock::now();
		if( pool && !captured && now - captureStart > std::chrono::seconds( 2 ) )
		{
			//halaman diam kadang tidak mengirim gambar baru setelah ganti ukuran
			StopCapture();
			try
			{
				StartCapture();
			}
			catch( ... )
			{
				WebLog( "capture gagal dimulai ulang " + Hex( winrt::to_hresult() ) );
				broken = true;
			}
		}
		if( frames > 0 && !counted && now - firstFrame > std::chrono::seconds( 10 ) )
		{
			counted = true;
			WebLog( "10 detik pertama: " + std::to_string( frames ) + " gambar" );
		}
	}

	//------------------------------------------------------------- gambar

	void CreateQueue()
	{
		using Create = HRESULT( WINAPI* )( DispatcherQueueOptions, ABI::Windows::System::IDispatcherQueueController** );
		const HMODULE module = LoadLibraryW( L"CoreMessaging.dll" );
		const auto create = module ? (Create)(void*)GetProcAddress( module, "CreateDispatcherQueueController" ) : nullptr;
		if( !create )
			winrt::throw_hresult( E_NOTIMPL );
		const DispatcherQueueOptions options = { sizeof( DispatcherQueueOptions ), DQTYPE_THREAD_CURRENT, DQTAT_COM_NONE };
		check_hresult( create( options, queue.put() ) );
	}

	void CreateDevice()
	{
		if( !device )
		{
			HRESULT hr = E_FAIL;
			for( D3D_DRIVER_TYPE type : { D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP } )
				if( FAILED( hr ) )
				{
					device = nullptr;
					context = nullptr;
					hr = D3D11CreateDevice( nullptr, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put() );
				}
			check_hresult( hr );
			//Resolume memakai perangkat ini dari thread render lewat interop
			com_ptr< ID3D10Multithread > threads;
			check_hresult( device->QueryInterface( __uuidof( ID3D10Multithread ), threads.put_void() ) );
			threads->SetMultithreadProtected( TRUE );
			swapChain = nullptr;
			com_ptr< IDXGIAdapter > adapter;
			DXGI_ADAPTER_DESC desc = {};
			if( SUCCEEDED( device.as< IDXGIDevice >()->GetAdapter( adapter.put() ) ) && SUCCEEDED( adapter->GetDesc( &desc ) ) )
				WebLog( "kartu grafis: " + ToUtf8( desc.Description ) );
		}
		com_ptr< IInspectable > wrapped;
		check_hresult( CreateDirect3D11DeviceFromDXGIDevice( device.as< IDXGIDevice >().get(), wrapped.put() ) );
		captureDevice = wrapped.as< directx::Direct3D11::IDirect3DDevice >();
	}

	void StartCapture()
	{
		const auto item = capture::GraphicsCaptureItem::CreateFromVisual( root );
		poolSize = { width, height };
		pool = capture::Direct3D11CaptureFramePool::Create( captureDevice, directx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, poolSize );
		poolEvent = pool.FrameArrived( [ this ]( const auto& sender, const auto& ) {
			try
			{
				Captured( sender );
			}
			catch( ... )
			{
				WebLog( "gambar gagal diambil " + Hex( winrt::to_hresult() ) );
				broken = true;
			}
		} );
		session = pool.CreateCaptureSession( item );
		session.StartCapture();
		captureStart = Clock::now();
		captured = false;
	}

	void StopCapture()
	{
		try
		{
			if( pool )
				pool.FrameArrived( poolEvent );
			if( session )
				session.Close();
			if( pool )
				pool.Close();
		}
		catch( ... )
		{
		}
		session = nullptr;
		pool = nullptr;
	}

	void Captured( const capture::Direct3D11CaptureFramePool& sender )
	{
		//hanya gambar terbaru yang dipakai
		capture::Direct3D11CaptureFrame frame{ nullptr };
		while( const auto next = sender.TryGetNextFrame() )
			frame = next;
		if( !frame )
			return;
		const auto size = frame.ContentSize();
		com_ptr< DxgiAccess > access;
		check_hresult( winrt::get_unknown( frame.Surface() )->QueryInterface( ID_DXGI_ACCESS, access.put_void() ) );
		com_ptr< ID3D11Texture2D > texture;
		check_hresult( access->GetInterface( __uuidof( ID3D11Texture2D ), texture.put_void() ) );
		//gambar dari sebelum ganti ukuran dilewati
		if( size.Width == width && size.Height == height && poolSize.Width == width && poolSize.Height == height )
		{
			Publish( texture.get() );
			captured = true;
		}
		if( size.Width != poolSize.Width || size.Height != poolSize.Height )
		{
			frame.Close();
			if( size.Width > 0 && size.Height > 0 )
			{
				poolSize = size;
				sender.Recreate( captureDevice, directx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, poolSize );
			}
		}
	}

	void Publish( ID3D11Texture2D* source )
	{
		int target = 0;
		{
			std::lock_guard< std::mutex > lock( mutex );
			while( target == ready || target == reading )
				++target;
		}
		//slot ini tidak disentuh thread lain sampai ready diganti
		Slot& slot = slots[ target ];
		if( slot.width != width || slot.height != height || slot.device != device )
		{
			D3D11_TEXTURE2D_DESC desc = {};
			desc.Width = width;
			desc.Height = height;
			desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
			desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
			slot = Slot();
			check_hresult( device->CreateTexture2D( &desc, nullptr, slot.texture.put() ) );
			slot.device = device;
			slot.width = width;
			slot.height = height;
		}
		const D3D11_BOX box = { 0, 0, 0, (UINT)width, (UINT)height, 1 };
		context->CopySubresourceRegion( slot.texture.get(), 0, 0, 0, 0, source, 0, &box );
		context->Flush();
		const std::shared_ptr< const WebImage > copy = useMemory ? Read( slot.texture.get() ) : nullptr;
		{
			std::lock_guard< std::mutex > lock( mutex );
			ready = target;
			image = copy;
			++serial;
		}
		if( frames++ == 0 )
		{
			firstFrame = Clock::now();
			WebLog( "gambar pertama diterima" );
		}
		Paint();
	}

	std::shared_ptr< const WebImage > Read( ID3D11Texture2D* texture )
	{
		D3D11_TEXTURE2D_DESC desc;
		texture->GetDesc( &desc );
		D3D11_TEXTURE2D_DESC old = {};
		if( staging )
			staging->GetDesc( &old );
		com_ptr< ID3D11Device > owner;
		if( staging )
			staging->GetDevice( owner.put() );
		if( old.Width != desc.Width || old.Height != desc.Height || owner != device )
		{
			desc.Usage = D3D11_USAGE_STAGING;
			desc.BindFlags = desc.MiscFlags = 0;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			staging = nullptr;
			check_hresult( device->CreateTexture2D( &desc, nullptr, staging.put() ) );
		}
		context->CopyResource( staging.get(), texture );
		D3D11_MAPPED_SUBRESOURCE map;
		check_hresult( context->Map( staging.get(), 0, D3D11_MAP_READ, 0, &map ) );
		auto out = std::make_shared< WebImage >();
		out->width = (int)desc.Width;
		out->height = (int)desc.Height;
		const size_t stride = (size_t)desc.Width * 4;
		out->data.resize( stride * desc.Height );
		for( UINT y = 0; y < desc.Height; ++y )
			memcpy( out->data.data() + y * stride, (const uint8_t*)map.pData + (size_t)y * map.RowPitch, stride );
		context->Unmap( staging.get(), 0 );
		return out;
	}

	void ApplySize()
	{
		if( !view || ( width == goalWidth && height == goalHeight ) )
			return;
		width = goalWidth;
		height = goalHeight;
		root.Size( { (float)width, (float)height } );
		controller->put_Bounds( RECT{ 0, 0, width, height } );
		captureStart = Clock::now();
		captured = false;
		Layout();
	}

	//----------------------------------------------------- jendela kontrol

	void CreateControl()
	{
		static const bool registered = [] {
			WNDCLASSW info = {};
			info.hInstance = ThisModule();
			info.hCursor = LoadCursorW( nullptr, (LPCWSTR)IDC_ARROW );
			info.hIcon = LoadIconW( nullptr, (LPCWSTR)IDI_APPLICATION );
			info.hbrBackground = (HBRUSH)( COLOR_BTNFACE + 1 );
			info.lpszClassName = L"WMGZWebControl";
			info.lpfnWndProc = &ControlProc;
			const bool first = RegisterClassW( &info ) != 0;
			info.style = CS_DBLCLKS;
			info.hIcon = nullptr;
			info.hbrBackground = (HBRUSH)GetStockObject( BLACK_BRUSH );
			info.lpszClassName = L"WMGZWebView";
			info.lpfnWndProc = &ViewProc;
			return first && RegisterClassW( &info ) != 0;
		}();
		const HWND created = registered ? CreateWindowExW( 0, L"WMGZWebControl", L"WMGZ_Web", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
			CW_USEDEFAULT, CW_USEDEFAULT, 1120, 720, nullptr, nullptr, ThisModule(), nullptr ) : nullptr;
		if( !created )
			winrt::throw_last_error();
		SetWindowLongPtrW( created, GWLP_USERDATA, (LONG_PTR)this );
		auto child = [ & ]( const wchar_t* type, const wchar_t* text, DWORD style, int id ) {
			return CreateWindowExW( 0, type, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, created, (HMENU)(INT_PTR)id, ThisModule(), nullptr );
		};
		backButton = child( L"BUTTON", L"Back", WS_DISABLED, COMMAND_BACK );
		forwardButton = child( L"BUTTON", L"Forward", WS_DISABLED, COMMAND_FORWARD );
		reloadButton = child( L"BUTTON", L"Reload", 0, COMMAND_RELOAD );
		address = child( L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, COMMAND_ADDRESS );
		viewWindow = child( L"WMGZWebView", L"", 0, 0 );
		if( !viewWindow )
			winrt::throw_last_error();
		SetWindowLongPtrW( viewWindow, GWLP_USERDATA, (LONG_PTR)this );
		SendMessageW( address, EM_SETLIMITTEXT, 4000, 0 );
		std::lock_guard< std::mutex > lock( taskMutex );
		window = created;
	}

	void Layout()
	{
		using GetDpi = UINT( WINAPI* )( HWND );
		static const auto getDpi = (GetDpi)(void*)GetProcAddress( GetModuleHandleW( L"user32.dll" ), "GetDpiForWindow" );
		const int dpi = getDpi ? (int)getDpi( window ) : 96;
		auto px = [ dpi ]( int size ) { return MulDiv( size, dpi, 96 ); };
		if( dpi != fontDpi )
		{
			fontDpi = dpi;
			const HFONT old = font;
			font = CreateFontW( -px( 13 ), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI" );
			for( HWND item : { backButton, forwardButton, reloadButton, address } )
				SendMessageW( item, WM_SETFONT, (WPARAM)font, TRUE );
			if( old )
				DeleteObject( old );
		}
		RECT area;
		GetClientRect( window, &area );
		const int gap = px( 6 ), high = px( 26 ), top = high + gap * 2;
		int x = gap;
		for( HWND item : { backButton, forwardButton, reloadButton } )
		{
			MoveWindow( item, x, gap, px( 72 ), high, TRUE );
			x += px( 72 ) + gap;
		}
		MoveWindow( address, x, gap, std::max( (int)area.right - x - gap, 10 ), high, TRUE );
		//halaman ditampilkan utuh, jadi perbandingan sisinya dijaga
		const int roomW = std::max( (int)area.right, 1 ), roomH = std::max( (int)area.bottom - top, 1 );
		const double ratio = std::min( (double)roomW / width, (double)roomH / height );
		const int w = std::max( (int)( width * ratio ), 1 ), h = std::max( (int)( height * ratio ), 1 );
		MoveWindow( viewWindow, ( roomW - w ) / 2, top + ( roomH - h ) / 2, w, h, TRUE );
		InvalidateRect( window, nullptr, TRUE );
		Paint();
	}

	void Paint()
	{
		if( !device || !IsWindowVisible( window ) || IsIconic( window ) )
			return;
		com_ptr< ID3D11Texture2D > source;
		{
			std::lock_guard< std::mutex > lock( mutex );
			if( ready < 0 || slots[ ready ].device != device || slots[ ready ].width != width || slots[ ready ].height != height )
				return;
			source = slots[ ready ].texture;
		}
		if( swapChain && ( chainWidth != width || chainHeight != height ) )
			if( FAILED( swapChain->ResizeBuffers( 0, width, height, DXGI_FORMAT_UNKNOWN, 0 ) ) )
				swapChain = nullptr;
		if( !swapChain )
		{
			//ukuran buffer mengikuti halaman, dan Windows yang mengecilkannya ke jendela
			DXGI_SWAP_CHAIN_DESC1 desc = {};
			desc.Width = width;
			desc.Height = height;
			desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
			desc.SampleDesc.Count = 1;
			desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
			desc.BufferCount = 2;
			desc.Scaling = DXGI_SCALING_STRETCH;
			desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
			desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
			com_ptr< IDXGIAdapter > adapter;
			com_ptr< IDXGIFactory2 > factory;
			if( FAILED( device.as< IDXGIDevice >()->GetAdapter( adapter.put() ) ) || FAILED( adapter->GetParent( __uuidof( IDXGIFactory2 ), factory.put_void() ) ) )
				return;
			const HRESULT hr = factory->CreateSwapChainForHwnd( device.get(), viewWindow, &desc, nullptr, nullptr, swapChain.put() );
			if( FAILED( hr ) )
			{
				if( !chainReported )
					WebLog( "jendela kontrol tidak bisa menampilkan gambar " + Hex( hr ) );
				chainReported = true;
				return;
			}
			factory->MakeWindowAssociation( viewWindow, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES );
		}
		chainWidth = width;
		chainHeight = height;
		com_ptr< ID3D11Texture2D > back;
		if( SUCCEEDED( swapChain->GetBuffer( 0, __uuidof( ID3D11Texture2D ), back.put_void() ) ) )
		{
			context->CopyResource( back.get(), source.get() );
			//tidak menunggu monitor operator, supaya gambar ke Resolume tidak tertahan
			swapChain->Present( 0, DXGI_PRESENT_DO_NOT_WAIT );
		}
	}

	void FocusPage()
	{
		if( controller )
			controller->MoveFocus( COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC );
	}

	static LRESULT CALLBACK ControlProc( HWND hwnd, UINT message, WPARAM w, LPARAM l )
	{
		Page* const page = (Page*)GetWindowLongPtrW( hwnd, GWLP_USERDATA );
		return page ? page->Control( hwnd, message, w, l ) : DefWindowProcW( hwnd, message, w, l );
	}
	static LRESULT CALLBACK ViewProc( HWND hwnd, UINT message, WPARAM w, LPARAM l )
	{
		Page* const page = (Page*)GetWindowLongPtrW( hwnd, GWLP_USERDATA );
		return page ? page->View( hwnd, message, w, l ) : DefWindowProcW( hwnd, message, w, l );
	}

	LRESULT Control( HWND hwnd, UINT message, WPARAM w, LPARAM l )
	{
		switch( message )
		{
		case RUN_TASKS:
			RunTasks();
			return 0;
		case WM_TIMER:
			if( w == TICK )
				Tick();
			else
				KillTimer( hwnd, w );
			if( w == LINK_TIMER )
				Open( home );
			else if( w == SIZE_TIMER )
				ApplySize();
			return 0;
		case WM_CLOSE://ditutup operator berarti disembunyikan, halamannya tetap jalan
			ShowWindow( hwnd, SW_HIDE );
			return 0;
		case WM_SIZE:
			if( w != SIZE_MINIMIZED )
				Layout();
			return 0;
		case WM_DPICHANGED:
		{
			const RECT* const r = (const RECT*)l;
			SetWindowPos( hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE );
			return 0;
		}
		case WM_MOVE:
			if( controller )
				controller->NotifyParentWindowPositionChanged();
			return 0;
		case WM_COMMAND:
			if( HIWORD( w ) == BN_CLICKED && view )
			{
				if( LOWORD( w ) == COMMAND_BACK )
					view->GoBack();
				else if( LOWORD( w ) == COMMAND_FORWARD )
					view->GoForward();
				else if( LOWORD( w ) == COMMAND_RELOAD )
					view->Reload();
				if( LOWORD( w ) != COMMAND_ADDRESS )
					FocusPage();
			}
			return 0;
		}
		return DefWindowProcW( hwnd, message, w, l );
	}

	LRESULT View( HWND hwnd, UINT message, WPARAM w, LPARAM l )
	{
		switch( message )
		{
		case WM_PAINT:
			ValidateRect( hwnd, nullptr );
			Paint();
			return 0;
		case WM_ERASEBKGND:
			if( swapChain )
				return 1;
			break;
		case WM_SETCURSOR:
			if( pointer && LOWORD( l ) == HTCLIENT )
			{
				SetCursor( pointer );
				return TRUE;
			}
			break;
		case WM_MOUSELEAVE:
			mouseInside = false;
			SetPointer( false, POINT() );
			if( input )
				input->SendMouseInput( COREWEBVIEW2_MOUSE_EVENT_KIND_LEAVE, COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS_NONE, 0, POINT{ 0, 0 } );
			return 0;
		}
		if( message >= WM_MOUSEFIRST && message <= WM_MOUSELAST && input )
		{
			Mouse( hwnd, message, w, l );
			return 0;
		}
		return DefWindowProcW( hwnd, message, w, l );
	}

	void Mouse( HWND hwnd, UINT message, WPARAM w, LPARAM l )
	{
		POINT at = { GET_X_LPARAM( l ), GET_Y_LPARAM( l ) };
		UINT32 data = 0;
		if( message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL )
		{
			ScreenToClient( hwnd, &at );//roda mouse memakai koordinat layar
			data = (UINT32)GET_WHEEL_DELTA_WPARAM( w );
		}
		else if( message == WM_XBUTTONDOWN || message == WM_XBUTTONUP || message == WM_XBUTTONDBLCLK )
			data = GET_XBUTTON_WPARAM( w );
		RECT area;
		GetClientRect( hwnd, &area );
		if( area.right < 1 || area.bottom < 1 )
			return;
		at.x = MulDiv( at.x, width, area.right );
		at.y = MulDiv( at.y, height, area.bottom );
		if( !mouseInside )
		{
			TRACKMOUSEEVENT track = { sizeof( track ), TME_LEAVE, hwnd, 0 };
			mouseInside = TrackMouseEvent( &track ) != 0;
		}
		SetPointer( at.x >= 0 && at.y >= 0 && at.x < width && at.y < height, at );
		const bool down = message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN || message == WM_MBUTTONDOWN ||
						  message == WM_LBUTTONDBLCLK || message == WM_RBUTTONDBLCLK || message == WM_MBUTTONDBLCLK;
		const bool up = message == WM_LBUTTONUP || message == WM_RBUTTONUP || message == WM_MBUTTONUP;
		if( down )
		{
			SetCapture( hwnd );//supaya drag tetap jalan walau mouse keluar jendela
			FocusPage();
		}
		//nilai COREWEBVIEW2_MOUSE_EVENT_KIND memang sama dengan nomor pesan Windows
		input->SendMouseInput( (COREWEBVIEW2_MOUSE_EVENT_KIND)message, (COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS)GET_KEYSTATE_WPARAM( w ), data, at );
		if( up && !( w & ( MK_LBUTTON | MK_RBUTTON | MK_MBUTTON ) ) && GetCapture() == hwnd )
			ReleaseCapture();
	}

	void SetPointer( bool visible, POINT at )
	{
		std::lock_guard< std::mutex > lock( mutex );
		cursor.visible = visible;
		cursor.x = (float)at.x;
		cursor.y = (float)at.y;
	}

	//dipakai dari banyak thread
	std::atomic< bool > closing{ false }, useMemory{ false };
	std::atomic< float > scrollGoal{ 0.0f };
	std::atomic< Clock::rep > lastUse{ 0 };
	std::mutex taskMutex;
	std::deque< std::function< void() > > tasks;
	HWND window = nullptr;//ditulis dengan taskMutex terkunci
	std::mutex mutex;
	State state = IDLE;
	std::string error;
	WebCursor cursor;
	Slot slots[ SLOTS ];
	int ready = -1, reading = -1;
	uint64_t serial = 0;
	std::shared_ptr< const WebImage > image;

	//hanya thread halaman
	std::wstring home, current;
	bool started = false, starting = false, restart = false, broken = false, muted = false, scrolling = false, mouseInside = false;
	int quiet = -1;
	float scrollSent = 0.0f;
	int width = 1920, height = 1080, goalWidth = 1920, goalHeight = 1080;
	unsigned int sessionId = 0;
	Clock::time_point lastStart, firstFrame, captureStart;
	uint64_t frames = 0;
	bool counted = false, captured = false;

	com_ptr< ABI::Windows::System::IDispatcherQueueController > queue;
	composition::ContainerVisual root{ nullptr }, webVisual{ nullptr };
	com_ptr< ICoreWebView2CompositionController > input;
	com_ptr< ICoreWebView2Controller > controller;
	com_ptr< ICoreWebView2 > view;

	com_ptr< ID3D11Device > device;
	com_ptr< ID3D11DeviceContext > context;
	com_ptr< ID3D11Texture2D > staging;
	directx::Direct3D11::IDirect3DDevice captureDevice{ nullptr };
	capture::Direct3D11CaptureFramePool pool{ nullptr };
	capture::GraphicsCaptureSession session{ nullptr };
	winrt::event_token poolEvent;
	winrt::Windows::Graphics::SizeInt32 poolSize = {};

	HWND backButton = nullptr, forwardButton = nullptr, reloadButton = nullptr, address = nullptr, viewWindow = nullptr;
	HFONT font = nullptr;
	int fontDpi = 0;
	HCURSOR pointer = nullptr;
	com_ptr< IDXGISwapChain1 > swapChain;
	int chainWidth = 0, chainHeight = 0;
	bool chainReported = false;
};

std::shared_ptr< WebPage > WebPage::Create()
{
	const auto page = std::make_shared< Page >();
	if( !page->Start() )
		page->Fail( "Browser gagal" );
	return page;
}
