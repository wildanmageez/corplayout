//Membuka PDF (lewat PDFium) dan PowerPoint, lalu menggambar halamannya di thread terpisah.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "SlideFile.h"
#include <windows.h>
#include <shlobj.h>
#include <fpdfview.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>

using Clock = std::chrono::steady_clock;

static std::wstring ToWide( const std::string& text )
{
	const int size = MultiByteToWideChar( CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0 );
	std::wstring out( size, L'\0' );
	if( size > 0 )
		MultiByteToWideChar( CP_UTF8, 0, text.data(), (int)text.size(), &out[ 0 ], size );
	return out;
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

bool PinModule()
{
	return ThisModule() != nullptr;
}

//%LOCALAPPDATA%\WMGZSlides\, kosong kalau tidak bisa dibuat
std::wstring DataFolder()
{
	wchar_t* base = nullptr;
	std::wstring folder;
	if( SUCCEEDED( SHGetKnownFolderPath( FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &base ) ) )
	{
		folder = std::wstring( base ) + L"\\WMGZSlides";
		if( !CreateDirectoryW( folder.c_str(), nullptr ) && GetLastError() != ERROR_ALREADY_EXISTS )
			folder.clear();
		else
			folder += L"\\";
	}
	CoTaskMemFree( base );
	return folder;
}

static bool ReadAll( const std::wstring& path, std::vector< uint8_t >& out )
{
	const HANDLE file = CreateFileW( path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr );
	if( file == INVALID_HANDLE_VALUE )
		return false;
	LARGE_INTEGER size = {};
	bool ok = GetFileSizeEx( file, &size ) && size.QuadPart > 0 && size.QuadPart < 2000000000;
	if( ok )
	{
		out.resize( (size_t)size.QuadPart );
		size_t at = 0;
		while( ok && at < out.size() )
		{
			DWORD got = 0;
			ok = ReadFile( file, out.data() + at, (DWORD)std::min< size_t >( out.size() - at, 1 << 24 ), &got, nullptr ) && got > 0;
			at += got;
		}
	}
	CloseHandle( file );
	return ok;
}

//nama sementara yang tidak bentrok dengan thread atau proses lain
static std::wstring TempName()
{
	static std::mutex mutex;
	static unsigned int counter = 0;
	std::lock_guard< std::mutex > lock( mutex );
	return L"tmp-" + std::to_wstring( GetCurrentProcessId() ) + L"-" + std::to_wstring( GetTickCount64() ) + L"-" + std::to_wstring( ++counter );
}

//PDFium tidak boleh dipanggil dari dua thread sekaligus, jadi semua pemakaian memegang mutex ini.
struct Pdfium
{
	std::mutex mutex;
	bool ready = false;
#define PDFIUM_FUNCTIONS( F )                                                                                     \
	F( FPDF_InitLibrary ) F( FPDF_LoadMemDocument64 ) F( FPDF_CloseDocument ) F( FPDF_GetPageCount )              \
	F( FPDF_GetLastError ) F( FPDF_LoadPage ) F( FPDF_ClosePage ) F( FPDF_GetPageWidthF ) F( FPDF_GetPageHeightF ) \
	F( FPDFBitmap_CreateEx ) F( FPDFBitmap_FillRect ) F( FPDFBitmap_Destroy ) F( FPDF_RenderPageBitmap )
#define DECLARE( name ) decltype( &::name ) name = nullptr;
	PDFIUM_FUNCTIONS( DECLARE )
#undef DECLARE

	static Pdfium& Instance()
	{
		static Pdfium* const instance = new Pdfium;//sengaja tidak dihapus, thread bisa hidup lebih lama
		return *instance;
	}

	bool Load()//panggil dengan mutex terkunci
	{
		if( ready )
			return true;
		//PDFium ditanam di DLL ini, dan disalin keluar sekali supaya bisa dimuat Windows
		const HRSRC found = FindResourceW( ThisModule(), L"PDFIUM", (LPCWSTR)RT_RCDATA );
		const HGLOBAL loaded = found ? LoadResource( ThisModule(), found ) : nullptr;
		const uint8_t* const bytes = loaded ? (const uint8_t*)LockResource( loaded ) : nullptr;
		const DWORD size = found ? SizeofResource( ThisModule(), found ) : 0;
		const std::wstring folder = DataFolder();
		if( !bytes || size == 0 || folder.empty() )
			return false;
		const std::wstring path = folder + L"pdfium-" PDFIUM_VERSION L".dll";
		auto same = [ & ] {
			std::vector< uint8_t > disk;
			return ReadAll( path, disk ) && disk.size() == size && std::equal( disk.begin(), disk.end(), bytes );
		};
		if( !same() )
		{
			const std::wstring temp = folder + TempName() + L".dll";
			const HANDLE file = CreateFileW( temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr );
			if( file == INVALID_HANDLE_VALUE )
				return false;
			DWORD written = 0;
			const bool ok = WriteFile( file, bytes, size, &written, nullptr ) && written == size;
			CloseHandle( file );
			if( !ok || !MoveFileExW( temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING ) )
				DeleteFileW( temp.c_str() );
			if( !same() )
				return false;
		}
		const HMODULE module = LoadLibraryExW( path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32 );
		if( !module )
			return false;
#define FIND( name )                                                                  \
	name = reinterpret_cast< decltype( name ) >( (void*)GetProcAddress( module, #name ) ); \
	if( !name )                                                                       \
		return false;
		PDFIUM_FUNCTIONS( FIND )
#undef FIND
		FPDF_InitLibrary();
		return ready = true;
	}
};

static std::string LowerExtension( const std::string& path )
{
	const size_t dot = path.find_last_of( '.' );
	std::string out = dot == std::string::npos ? "" : path.substr( dot + 1 );
	for( char& c : out )
		c = c >= 'A' && c <= 'Z' ? (char)( c + 32 ) : c;
	return out;
}

//hasil konversi yang tidak dipakai 60 hari dibuang
static void CleanCache( const std::wstring& folder )
{
	FILETIME now;
	GetSystemTimeAsFileTime( &now );
	const uint64_t limit = ( (uint64_t)now.dwHighDateTime << 32 | now.dwLowDateTime ) - 60ull * 24 * 3600 * 10000000;
	WIN32_FIND_DATAW data;
	const HANDLE find = FindFirstFileW( ( folder + L"ppt-*.pdf" ).c_str(), &data );
	if( find == INVALID_HANDLE_VALUE )
		return;
	do
		if( ( (uint64_t)data.ftLastWriteTime.dwHighDateTime << 32 | data.ftLastWriteTime.dwLowDateTime ) < limit )
			DeleteFileW( ( folder + data.cFileName ).c_str() );
	while( FindNextFileW( find, &data ) );
	FindClose( find );
}

class SlideFileImpl : public SlideFile, public std::enable_shared_from_this< SlideFileImpl >
{
public:
	SlideFileImpl( const std::string& path, bool fresh ) :
		path( ToWide( path ) ), extension( ToWide( LowerExtension( path ) ) ), fresh( fresh ) {}

	void Start()
	{
		const std::shared_ptr< SlideFileImpl > self = shared_from_this();
		try
		{
			if( !ThisModule() )
				throw 0;
			std::thread( [ self ] {
				try
				{
					self->Run();
				}
				catch( ... )
				{
					self->Fail( "Memori tidak cukup" );
				}
			} ).detach();
		}
		catch( ... )
		{
			Fail( "Gagal dibuka" );
		}
	}

	void Close() override
	{
		std::lock_guard< std::mutex > lock( mutex );
		stop = true;
		wake.notify_all();
	}
	State Status() override
	{
		std::lock_guard< std::mutex > lock( mutex );
		return state;
	}
	double Seconds() override { return std::chrono::duration< double >( Clock::now() - started ).count(); }
	std::string Error() override
	{
		std::lock_guard< std::mutex > lock( mutex );
		return error;
	}
	int Pages() override
	{
		std::lock_guard< std::mutex > lock( mutex );
		return pages;
	}

	void Want( const std::vector< int >& newPages, int width, int height, SlideFit newFit ) override
	{
		std::lock_guard< std::mutex > lock( mutex );
		if( wanted == newPages && viewWidth == width && viewHeight == height && fit == newFit )
			return;
		if( viewWidth != width || viewHeight != height || fit != newFit )
			++layout;
		wanted = newPages;
		viewWidth = width;
		viewHeight = height;
		fit = newFit;
		wake.notify_all();
	}

	std::shared_ptr< const SlideImage > Image( int page ) override
	{
		std::lock_guard< std::mutex > lock( mutex );
		const auto found = images.find( page );
		return found == images.end() ? nullptr : found->second.image;
	}

private:
	struct Rendered
	{
		std::shared_ptr< const SlideImage > image;//null = halaman rusak
		unsigned int layout;
	};

	void Fail( const std::string& text )
	{
		std::lock_guard< std::mutex > lock( mutex );
		state = FAILED;
		error = text;
	}

	//mengembalikan lokasi PDF hasil konversi; kosong = gagal
	std::wstring Convert( std::string& problem )
	{
		WIN32_FILE_ATTRIBUTE_DATA info = {};
		if( !GetFileAttributesExW( path.c_str(), GetFileExInfoStandard, &info ) )
		{
			problem = "File tidak ada";
			return L"";
		}
		const std::wstring folder = DataFolder();
		if( folder.empty() )
		{
			problem = "Folder tidak bisa ditulis";
			return L"";
		}
		//FNV-1a dari lokasi, waktu dan ukuran: file yang direvisi otomatis dikonversi ulang
		uint64_t hash = 14695981039346656037ull;
		auto mix = [ & ]( const void* data, size_t size ) {
			for( size_t i = 0; i < size; ++i )
				hash = ( hash ^ ( (const uint8_t*)data )[ i ] ) * 1099511628211ull;
		};
		mix( path.data(), path.size() * sizeof( wchar_t ) );
		mix( &info.ftLastWriteTime, sizeof( info.ftLastWriteTime ) );
		mix( &info.nFileSizeLow, sizeof( info.nFileSizeLow ) );
		wchar_t name[ 32 ];
		swprintf( name, 32, L"ppt-%08x%08x.pdf", (unsigned int)( hash >> 32 ), (unsigned int)hash );
		const std::wstring pdf = folder + name;

		//satu konversi pada satu waktu, karena PowerPoint hanya jalan satu
		static std::mutex* const converting = new std::mutex;
		std::lock_guard< std::mutex > convertLock( *converting );
		if( !fresh && GetFileAttributesW( pdf.c_str() ) != INVALID_FILE_ATTRIBUTES )
			return pdf;
		{
			std::lock_guard< std::mutex > lock( mutex );
			if( stop )
				return L"";
			state = CONVERTING;
		}
		CleanCache( folder );
		//PowerPoint membuka salinan, jadi file aslinya aman dan boleh sedang terbuka
		const std::wstring temp = folder + TempName();
		const std::wstring copy = temp + L"." + extension, output = temp + L".pdf";
		if( !CopyFileW( path.c_str(), copy.c_str(), TRUE ) )
			problem = "File tidak bisa dibaca";
		else
		{
			SetFileAttributesW( copy.c_str(), FILE_ATTRIBUTE_NORMAL );
			const HRESULT com = CoInitializeEx( nullptr, COINIT_MULTITHREADED );
			problem = PowerPointToPdf( copy, output );
			if( SUCCEEDED( com ) )
				CoUninitialize();
			if( problem.empty() && !MoveFileExW( output.c_str(), pdf.c_str(), MOVEFILE_REPLACE_EXISTING ) )
				problem = "PPT gagal jadi PDF";
		}
		DeleteFileW( copy.c_str() );
		DeleteFileW( output.c_str() );
		return problem.empty() ? pdf : L"";
	}

	void Run()
	{
		std::wstring pdf = path;
		std::string problem;
		if( extension != L"pdf" )
			pdf = Convert( problem );
		{
			std::lock_guard< std::mutex > lock( mutex );
			if( stop )
				return;
		}
		if( pdf.empty() )
			return Fail( problem );
		//dibaca ke memori, jadi flashdisk boleh dicabut dan file boleh ditimpa
		std::vector< uint8_t > bytes;
		if( !ReadAll( pdf, bytes ) )
			return Fail( GetFileAttributesW( pdf.c_str() ) == INVALID_FILE_ATTRIBUTES ? "File tidak ada" : "File tidak bisa dibaca" );

		Pdfium& lib = Pdfium::Instance();
		FPDF_DOCUMENT document = nullptr;
		{
			std::lock_guard< std::mutex > pdfLock( lib.mutex );
			if( !lib.Load() )
				return Fail( "Mesin PDF gagal dimuat" );
			document = lib.FPDF_LoadMemDocument64( bytes.data(), bytes.size(), nullptr );
			const int count = document ? lib.FPDF_GetPageCount( document ) : 0;
			if( count <= 0 )
			{
				const bool locked = !document && lib.FPDF_GetLastError() == FPDF_ERR_PASSWORD;
				if( document )
					lib.FPDF_CloseDocument( document );
				return Fail( locked ? "PDF dikunci password" : "PDF rusak" );
			}
			std::lock_guard< std::mutex > lock( mutex );
			pages = count;
			state = READY;
		}
		try
		{
			RenderLoop( lib, document );
		}
		catch( ... )
		{
			//kehabisan memori: gambar yang sudah ada tetap dipakai
		}
		std::lock_guard< std::mutex > pdfLock( lib.mutex );
		lib.FPDF_CloseDocument( document );
	}

	void RenderLoop( Pdfium& lib, FPDF_DOCUMENT document )
	{
		for( ;; )
		{
			int page = -1, width = 0, height = 0;
			SlideFit how = FIT_INSIDE;
			unsigned int version = 0;
			{
				std::unique_lock< std::mutex > lock( mutex );
				wake.wait( lock, [ & ] {
					if( stop )
						return true;
					for( int want : wanted )
					{
						const auto found = images.find( want );
						if( want >= 0 && want < pages && viewWidth > 0 && ( found == images.end() || found->second.layout != layout ) )
						{
							page = want;
							return true;
						}
					}
					return false;
				} );
				if( stop )
					return;
				for( auto it = images.begin(); it != images.end(); )
					it = std::find( wanted.begin(), wanted.end(), it->first ) == wanted.end() ? images.erase( it ) : std::next( it );
				width = viewWidth;
				height = viewHeight;
				how = fit;
				version = layout;
			}
			std::shared_ptr< const SlideImage > image;
			{
				std::lock_guard< std::mutex > pdfLock( lib.mutex );
				image = Render( lib, document, page, width, height, how );
			}
			std::lock_guard< std::mutex > lock( mutex );
			images[ page ] = { image, version };
		}
	}

	static std::shared_ptr< const SlideImage > Render( Pdfium& lib, FPDF_DOCUMENT document, int number, int width, int height, SlideFit fit )
	{
		const FPDF_PAGE page = lib.FPDF_LoadPage( document, number );
		if( !page )
			return nullptr;
		const double pageW = std::max( lib.FPDF_GetPageWidthF( page ), 1.0f ), pageH = std::max( lib.FPDF_GetPageHeightF( page ), 1.0f );
		double w = width, h = height;
		if( fit != FIT_STRETCH )
		{
			const double scale = fit == FIT_FILL ? std::max( w / pageW, h / pageH ) : std::min( w / pageW, h / pageH );
			w = pageW * scale;
			h = pageH * scale;
		}
		//batas aman: 8192 per sisi dan 32 juta piksel
		const double shrink = std::min( { 1.0, 8192.0 / w, 8192.0 / h, std::sqrt( 32e6 / ( w * h ) ) } );
		auto image = std::make_shared< SlideImage >();
		image->page = number;
		image->aspect = (float)( pageW / pageH );
		image->width = std::max( 1, (int)std::lround( w * shrink ) );
		image->height = std::max( 1, (int)std::lround( h * shrink ) );
		FPDF_BITMAP bitmap = nullptr;
		try
		{
			image->data.resize( (size_t)image->width * image->height * 4 );
			bitmap = lib.FPDFBitmap_CreateEx( image->width, image->height, FPDFBitmap_BGRx, image->data.data(), image->width * 4 );
		}
		catch( const std::bad_alloc& )
		{
		}
		if( bitmap )
		{
			lib.FPDFBitmap_FillRect( bitmap, 0, 0, image->width, image->height, 0xFFFFFFFF );
			lib.FPDF_RenderPageBitmap( bitmap, page, 0, 0, image->width, image->height, 0, FPDF_ANNOT );
			lib.FPDFBitmap_Destroy( bitmap );
		}
		lib.FPDF_ClosePage( page );
		return bitmap ? image : nullptr;
	}

	const std::wstring path, extension;
	const bool fresh;
	const Clock::time_point started = Clock::now();
	std::mutex mutex;
	std::condition_variable wake;
	bool stop = false;
	State state = OPENING;
	std::string error;
	int pages = 0;
	std::vector< int > wanted;
	int viewWidth = 0, viewHeight = 0;
	SlideFit fit = FIT_INSIDE;
	unsigned int layout = 0;
	std::map< int, Rendered > images;
};

std::shared_ptr< SlideFile > SlideFile::Open( const std::string& path, bool fresh )
{
	auto file = std::make_shared< SlideFileImpl >( path, fresh );
	file->Start();
	return file;
}
