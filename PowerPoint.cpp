//Mengubah PPT/PPTX jadi PDF dengan PowerPoint yang terpasang di komputer.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "SlideFile.h"
#include <windows.h>
#include <oleauto.h>
#include <initializer_list>

namespace
{
//VARIANT yang membersihkan dirinya sendiri
class Value
{
public:
	Value() { VariantInit( &v ); }
	Value( long number ) : Value()
	{
		v.vt = VT_I4;
		v.lVal = number;
	}
	Value( const std::wstring& text ) : Value()
	{
		v.vt = VT_BSTR;
		v.bstrVal = SysAllocStringLen( text.data(), (UINT)text.size() );
	}
	Value( const Value& other ) : Value() { VariantCopy( &v, const_cast< VARIANT* >( &other.v ) ); }
	Value& operator=( const Value& other )
	{
		if( this != &other )
			VariantCopy( &v, const_cast< VARIANT* >( &other.v ) );
		return *this;
	}
	~Value() { VariantClear( &v ); }

	IDispatch* Object() const { return v.vt == VT_DISPATCH ? v.pdispVal : nullptr; }
	long Number() const
	{
		Value number;
		return SUCCEEDED( VariantChangeType( &number.v, const_cast< VARIANT* >( &v ), 0, VT_I4 ) ) ? number.v.lVal : 0;
	}
	VARIANT v;
};

HRESULT Invoke( IDispatch* object, WORD kind, const wchar_t* name, std::initializer_list< Value > args, Value* result )
{
	if( !object )
		return E_POINTER;
	DISPID id;
	LPOLESTR text = const_cast< LPOLESTR >( name );
	VARIANT reversed[ 4 ];//COM meminta urutan argumen terbalik
	if( args.size() > 4 )
		return E_INVALIDARG;
	UINT count = (UINT)args.size(), at = count;
	for( const Value& arg : args )
		reversed[ --at ] = arg.v;//hanya dipinjam
	DISPID put = DISPID_PROPERTYPUT;
	DISPPARAMS params = { reversed, nullptr, count, 0 };
	if( kind == DISPATCH_PROPERTYPUT )
	{
		params.rgdispidNamedArgs = &put;
		params.cNamedArgs = 1;
	}
	HRESULT hr = E_FAIL;
	//PowerPoint menolak panggilan selama masih sibuk, misalnya saat baru dibuka
	for( int attempt = 0; attempt < 120; ++attempt )
	{
		hr = object->GetIDsOfNames( IID_NULL, &text, 1, LOCALE_USER_DEFAULT, &id );
		if( SUCCEEDED( hr ) )
		{
			Value out;
			hr = object->Invoke( id, IID_NULL, LOCALE_USER_DEFAULT, kind, &params, &out.v, nullptr, nullptr );
			if( SUCCEEDED( hr ) && result )
				*result = out;
		}
		if( hr != RPC_E_CALL_REJECTED && hr != RPC_E_SERVERCALL_RETRYLATER )
			break;
		Sleep( 250 );
	}
	return hr;
}

Value Get( IDispatch* object, const wchar_t* name )
{
	Value out;
	Invoke( object, DISPATCH_PROPERTYGET, name, {}, &out );
	return out;
}

HRESULT Call( IDispatch* object, const wchar_t* name, std::initializer_list< Value > args = {}, Value* result = nullptr )
{
	return Invoke( object, DISPATCH_METHOD, name, args, result );
}
}

std::string ExportSlides( IDispatch* app, bool wasRunning, const std::wstring& source, const std::wstring& pdf )
{
	const long YES = -1, NO = 0, NO_ALERTS = 1, NO_MACROS = 3, AS_PDF = 32;
	const Value alerts = Get( app, L"DisplayAlerts" ), macros = Get( app, L"AutomationSecurity" );
	Invoke( app, DISPATCH_PROPERTYPUT, L"DisplayAlerts", { NO_ALERTS }, nullptr );
	Invoke( app, DISPATCH_PROPERTYPUT, L"AutomationSecurity", { NO_MACROS }, nullptr );

	std::string error;
	const Value presentations = Get( app, L"Presentations" );
	{
		Value deck;
		//ReadOnly, Untitled, tanpa jendela
		if( FAILED( Call( presentations.Object(), L"Open", { source, YES, NO, NO }, &deck ) ) || !deck.Object() )
			error = "PPT tidak bisa dibuka";
		else
		{
			//slide yang disembunyikan tidak ikut, sama seperti slideshow. Yang diubah hanya salinan.
			const Value slides = Get( deck.Object(), L"Slides" );
			const long total = Get( slides.Object(), L"Count" ).Number();
			long hidden = 0;
			for( int pass = 0; pass < 2; ++pass )
			{
				if( pass == 1 && ( hidden == 0 || hidden == total ) )
					break;
				for( long i = total; i >= 1; --i )
				{
					Value slide;
					if( FAILED( Call( slides.Object(), L"Item", { i }, &slide ) ) )
						continue;
					const Value transition = Get( slide.Object(), L"SlideShowTransition" );
					if( Get( transition.Object(), L"Hidden" ).Number() == 0 )
						continue;
					if( pass == 0 )
						++hidden;
					else
						Call( slide.Object(), L"Delete" );
				}
			}
			if( total == 0 )
				error = "PPT kosong";
			else if( FAILED( Call( deck.Object(), L"SaveAs", { pdf, AS_PDF, NO } ) ) )
				error = "PPT gagal jadi PDF";
			Invoke( deck.Object(), DISPATCH_PROPERTYPUT, L"Saved", { YES }, nullptr );
			Call( deck.Object(), L"Close" );
		}
	}

	if( !wasRunning && presentations.Object() && Get( presentations.Object(), L"Count" ).Number() == 0 )
		Call( app, L"Quit" );
	else
	{
		//PowerPoint sedang dipakai orang: kembalikan setelannya
		if( alerts.v.vt != VT_EMPTY )
			Invoke( app, DISPATCH_PROPERTYPUT, L"DisplayAlerts", { alerts }, nullptr );
		if( macros.v.vt != VT_EMPTY )
			Invoke( app, DISPATCH_PROPERTYPUT, L"AutomationSecurity", { macros }, nullptr );
	}
	return error;
}

std::string PowerPointToPdf( const std::wstring& source, const std::wstring& pdf )
{
	CLSID id;
	if( FAILED( CLSIDFromProgID( L"PowerPoint.Application", &id ) ) )
		return "PowerPoint tidak ada";
	IUnknown* running = nullptr;
	const bool wasRunning = SUCCEEDED( GetActiveObject( id, nullptr, &running ) ) && running;
	if( running )
		running->Release();
	IDispatch* app = nullptr;
	if( FAILED( CoCreateInstance( id, nullptr, CLSCTX_LOCAL_SERVER, IID_IDispatch, (void**)&app ) ) || !app )
		return "PowerPoint gagal jalan";
	const std::string error = ExportSlides( app, wasRunning, source, pdf );
	app->Release();
	return error;
}
