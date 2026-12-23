#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "Clicker.h"
#include "SlideFile.h"
#include <windows.h>
#include <algorithm>
#include <thread>

Clicker& Clicker::Get()
{
	static Clicker* const instance = new Clicker;//sengaja tidak dihapus, thread-nya hidup terus
	return *instance;
}

void Clicker::Start()
{
	std::lock_guard< std::mutex > lock( mutex );
	if( started )
		return;
	started = true;
	try
	{
		if( !PinModule() )
			throw 0;
		std::thread( [ this ] {
			try
			{
				Run();
			}
			catch( ... )
			{
				std::lock_guard< std::mutex > lock( mutex );
				failed = true;
			}
		} ).detach();
	}
	catch( ... )
	{
		failed = true;
	}
}

bool Clicker::Failed()
{
	std::lock_guard< std::mutex > lock( mutex );
	return failed;
}

Clicker::State Clicker::Status()
{
	std::lock_guard< std::mutex > lock( mutex );
	if( waiting && Clock::now() - waitStart > std::chrono::seconds( 15 ) )
		waiting = false;
	return waiting ? WAITING : paired.empty() ? ANY_KEYBOARD : PAIRED;
}

void Clicker::Pair()
{
	std::lock_guard< std::mutex > lock( mutex );
	if( waiting )
	{
		paired.clear();
		dirty = true;
	}
	waiting = !waiting;
	waitStart = Clock::now();
}

std::vector< Click > Clicker::Read( uint64_t& from )
{
	std::lock_guard< std::mutex > lock( mutex );
	const size_t count = (size_t)std::min< uint64_t >( serial - std::min( from, serial ), clicks.size() );
	from = serial;
	return std::vector< Click >( clicks.end() - count, clicks.end() );
}

//Bagian nama alat yang tetap sama walaupun dipindah ke lubang USB lain:
//\\?\HID#VID_046D&PID_C538&MI_00#7&1a2b#{...} menjadi HID#VID_046D&PID_C538
std::wstring Clicker::DeviceId( const std::wstring& path )
{
	std::wstring id = path;
	for( wchar_t& c : id )
		c = c >= L'a' && c <= L'z' ? (wchar_t)( c - 32 ) : c;
	if( id.compare( 0, 4, L"\\\\?\\" ) == 0 || id.compare( 0, 4, L"\\??\\" ) == 0 )
		id.erase( 0, 4 );
	const size_t first = id.find( L'#' );
	if( first != std::wstring::npos )
		id = id.substr( 0, id.find( L'#', first + 1 ) );
	for( const wchar_t* part : { L"&MI_", L"&COL" } )
		id = id.substr( 0, id.find( part ) );
	return id;
}

void Clicker::Key( const std::wstring& device, unsigned int vk, bool down, Clock::time_point now )
{
	std::lock_guard< std::mutex > lock( mutex );
	const auto key = std::make_pair( device, vk );
	if( !down )
	{
		held.erase( key );
		return;
	}
	//tombol yang ditahan dikirim berulang-ulang oleh Windows, dan itu tetap satu klik
	const auto last = held.find( key );
	const bool repeat = last != held.end() && now - last->second < std::chrono::milliseconds( 1100 );
	held[ key ] = now;
	if( repeat )
		return;

	const bool page = vk == VK_NEXT || vk == VK_PRIOR;
	Click click;
	switch( vk )
	{
	case VK_NEXT: case VK_RIGHT: case VK_DOWN: case VK_SPACE:
		click = CLICK_NEXT;
		break;
	case VK_PRIOR: case VK_LEFT: case VK_UP: case VK_BACK:
		click = CLICK_PREV;
		break;
	case 'B': case VK_OEM_PERIOD:
		click = CLICK_BLACK;
		break;
	default:
		return;
	}
	if( waiting && now - waitStart <= std::chrono::seconds( 15 ) )
	{
		if( device.empty() )
			return;
		paired = device;
		waiting = false;
		dirty = true;
		return;//pencetan ini hanya untuk memasangkan
	}
	//tanpa pasangan, hanya Page Up/Down yang dianggap clicker supaya mengetik tidak memindahkan slide
	if( paired.empty() ? !page : device != paired )
		return;
	clicks.push_back( click );
	++serial;
	if( clicks.size() > 32 )
		clicks.pop_front();
}

void Clicker::Load()
{
	const HANDLE file = CreateFileW( ( DataFolder() + L"clicker.txt" ).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr );
	if( file == INVALID_HANDLE_VALUE )
		return;
	wchar_t text[ 512 ];
	DWORD size = 0;
	if( ReadFile( file, text, sizeof( text ), &size, nullptr ) )
	{
		std::lock_guard< std::mutex > lock( mutex );
		if( !dirty )
			paired.assign( text, size / sizeof( wchar_t ) );
	}
	CloseHandle( file );
}

void Clicker::Save( const std::wstring& id )
{
	const std::wstring folder = DataFolder(), path = folder + L"clicker.txt";
	if( folder.empty() )
		return;
	if( id.empty() )
	{
		DeleteFileW( path.c_str() );
		return;
	}
	const HANDLE file = CreateFileW( path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr );
	if( file == INVALID_HANDLE_VALUE )
		return;
	DWORD written = 0;
	WriteFile( file, id.data(), (DWORD)( std::min< size_t >( id.size(), 512 ) * sizeof( wchar_t ) ), &written, nullptr );
	CloseHandle( file );
}

void Clicker::Run()
{
	Load();
	//Satu program hanya boleh punya satu penerima Raw Input untuk keyboard. Kalau Resolume sudah memakainya, jangan direbut.
	bool taken = false;
	UINT count = 0;
	GetRegisteredRawInputDevices( nullptr, &count, sizeof( RAWINPUTDEVICE ) );
	if( count > 0 )
	{
		std::vector< RAWINPUTDEVICE > list( count );
		const UINT got = GetRegisteredRawInputDevices( list.data(), &count, sizeof( RAWINPUTDEVICE ) );
		for( UINT i = 0; got != (UINT)-1 && i < got; ++i )
			taken = taken || ( list[ i ].usUsagePage == 1 && list[ i ].usUsage == 6 );
	}
	const HWND window = taken ? nullptr : CreateWindowExW( 0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr );
	RAWINPUTDEVICE keyboard = { 1, 6, RIDEV_INPUTSINK, window };
	if( !window || !RegisterRawInputDevices( &keyboard, 1, sizeof( keyboard ) ) )
	{
		if( window )
			DestroyWindow( window );
		std::lock_guard< std::mutex > lock( mutex );
		failed = true;
		return;
	}
	SetTimer( window, 1, 500, nullptr );//menyimpan pasangan baru

	MSG message;
	while( GetMessageW( &message, nullptr, 0, 0 ) > 0 )
	{
		if( message.message == WM_INPUT )
		{
			RAWINPUT input;
			UINT size = sizeof( input );
			if( GetRawInputData( (HRAWINPUT)message.lParam, RID_INPUT, &input, &size, sizeof( RAWINPUTHEADER ) ) != (UINT)-1 && input.header.dwType == RIM_TYPEKEYBOARD )
			{
				wchar_t name[ 512 ] = {};
				UINT length = 511;
				if( !input.header.hDevice || GetRawInputDeviceInfoW( input.header.hDevice, RIDI_DEVICENAME, name, &length ) == (UINT)-1 )
					name[ 0 ] = 0;
				Key( DeviceId( name ), input.data.keyboard.VKey, !( input.data.keyboard.Flags & RI_KEY_BREAK ), Clock::now() );
			}
		}
		else if( message.message == WM_TIMER )
		{
			std::wstring id;
			bool save;
			{
				std::lock_guard< std::mutex > lock( mutex );
				save = dirty;
				dirty = false;
				id = paired;
			}
			if( save )
				Save( id );
		}
		DispatchMessageW( &message );
	}
}
