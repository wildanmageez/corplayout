//Plugin "WMGZ_Web": menampilkan halaman web dari sebuah link.
#include <FFGLSDK.h>
#include <algorithm>
#include <cmath>
#include <mutex>
#include "WebPage.h"
#include "WebTexture.h"
using namespace ffglex;

enum Param : FFUInt32
{
	LINK, CONTROL, HOME, BACK, FORWARD, RELOAD,
	SCROLL, SCROLL_DOWN, SCROLL_UP,
	RESOLUTION, WIDTH, HEIGHT,
	MUTE, CURSOR,
	CREDIT, NUM_PARAMS
};
enum Size { LANDSCAPE, PORTRAIT, COMPOSITION, CUSTOM };
static const float MIN_SIZE = 200.0f, MAX_SIZE = 4096.0f;

static const char vertexCode[] = R"(#version 410 core
layout( location = 0 ) in vec4 vPosition;
layout( location = 1 ) in vec2 vUV;
out vec2 uv;
void main()
{
	gl_Position = vPosition;
	uv = vUV;
}
)";

//warna halaman sudah premultiplied
static const char fragmentCode[] = R"(#version 410 core
uniform sampler2D Page;
uniform vec2 Area;//ukuran layar dibanding halaman
uniform vec2 PageSize;
uniform vec3 Cursor;//x, y, besar. besar 0 = tidak ada
uniform float HasPage;
in vec2 uv;
out vec4 fragColor;

const vec2 arrow[ 7 ] = vec2[]( vec2( 0.0, 0.0 ), vec2( 0.0, 17.0 ), vec2( 4.0, 13.2 ), vec2( 6.6, 19.2 ), vec2( 9.2, 18.1 ), vec2( 6.7, 12.2 ), vec2( 12.2, 12.2 ) );

//jarak ke tepi panah, negatif di dalam
float Arrow( vec2 p )
{
	float d = dot( p - arrow[ 0 ], p - arrow[ 0 ] );
	float s = 1.0;
	for( int i = 0, j = 6; i < 7; j = i, i++ )
	{
		vec2 e = arrow[ j ] - arrow[ i ], w = p - arrow[ i ];
		vec2 b = w - e * clamp( dot( w, e ) / dot( e, e ), 0.0, 1.0 );
		d = min( d, dot( b, b ) );
		bvec3 c = bvec3( p.y >= arrow[ i ].y, p.y < arrow[ j ].y, e.x * w.y > e.y * w.x );
		if( all( c ) || all( not( c ) ) )
			s = -s;
	}
	return s * sqrt( d );
}

void main()
{
	vec2 at = ( uv - 0.5 ) * Area + 0.5;
	at.y = 1.0 - at.y;
	if( HasPage < 0.5 || any( greaterThan( abs( at - 0.5 ), vec2( 0.5 ) ) ) )
	{
		fragColor = vec4( 0.0 );
		return;
	}
	fragColor = texture( Page, at );
	if( Cursor.z > 0.0 )
	{
		float d = Arrow( ( at * PageSize - Cursor.xy ) / Cursor.z );
		float soft = 0.5 / Cursor.z;
		fragColor = mix( fragColor, vec4( 0.0, 0.0, 0.0, 1.0 ), 1.0 - smoothstep( 1.0 - soft, 1.0 + soft, d ) );
		fragColor = mix( fragColor, vec4( 1.0 ), 1.0 - smoothstep( -soft, soft, d ) );
	}
}
)";

class WMGZWeb : public CFFGLPlugin
{
public:
	WMGZWeb()
	{
		SetMinInputs( 0 );
		SetMaxInputs( 0 );
		//Resolume memotong nama parameter jadi 16 huruf. 16 huruf pertama tiap nama harus unik,
		//kalau tidak Resolume bisa crash saat dibuka.
		SetParamInfo( LINK, "Link", FF_TYPE_TEXT, "" );
		SetParamInfo( CONTROL, "Jendela Kontrol", FF_TYPE_EVENT, false );
		SetParamInfo( HOME, "Ke Link Awal", FF_TYPE_EVENT, false );
		SetParamInfo( BACK, "Back", FF_TYPE_EVENT, false );
		SetParamInfo( FORWARD, "Forward", FF_TYPE_EVENT, false );
		SetParamInfo( RELOAD, "Reload", FF_TYPE_EVENT, false );
		SetParamInfo( SCROLL, "Posisi Scroll", FF_TYPE_STANDARD, values[ SCROLL ] );
		SetParamInfo( SCROLL_DOWN, "Scroll Turun", FF_TYPE_EVENT, false );
		SetParamInfo( SCROLL_UP, "Scroll Naik", FF_TYPE_EVENT, false );
		SetOptionParamInfo( RESOLUTION, "Ukuran", 4, values[ RESOLUTION ] );
		SetParamElementInfo( RESOLUTION, LANDSCAPE, "1920 x 1080", 0.0f );
		SetParamElementInfo( RESOLUTION, PORTRAIT, "1080 x 1920", 1.0f );
		SetParamElementInfo( RESOLUTION, COMPOSITION, "Ikut Komposisi", 2.0f );
		SetParamElementInfo( RESOLUTION, CUSTOM, "Custom", 3.0f );
		SetParamInfo( WIDTH, "Lebar Custom", FF_TYPE_INTEGER, values[ WIDTH ] );
		SetParamRange( WIDTH, MIN_SIZE, MAX_SIZE );
		SetParamInfo( HEIGHT, "Tinggi Custom", FF_TYPE_INTEGER, values[ HEIGHT ] );
		SetParamRange( HEIGHT, MIN_SIZE, MAX_SIZE );
		SetParamInfo( MUTE, "Mute", FF_TYPE_BOOLEAN, false );
		SetParamInfo( CURSOR, "Tampil Kursor", FF_TYPE_BOOLEAN, true );
		SetParamInfo( CREDIT, "Built by WMGZ", FF_TYPE_EVENT, false );
	}

	~WMGZWeb() override
	{
		if( page )
			page->Close();
	}

	FFResult InitGL( const FFGLViewportStruct* vp ) override
	{
		if( !shader.Compile( vertexCode, fragmentCode ) || !quad.Initialise() )
		{
			DeInitGL();
			return FF_FAIL;
		}
		std::lock_guard< std::mutex > lock( mutex );
		if( vp->width > 0 && vp->height > 0 )
		{
			viewWidth = (int)vp->width;
			viewHeight = (int)vp->height;
			ApplySize();
		}
		return CFFGLPlugin::InitGL( vp );
	}

	FFResult ProcessOpenGL( ProcessOpenGLStruct* ) override
	{
		GLint viewport[ 4 ];
		glGetIntegerv( GL_VIEWPORT, viewport );
		if( viewport[ 2 ] < 1 || viewport[ 3 ] < 1 )
			return FF_FAIL;
		std::lock_guard< std::mutex > lock( mutex );
		if( viewWidth != viewport[ 2 ] || viewHeight != viewport[ 3 ] )
		{
			viewWidth = viewport[ 2 ];
			viewHeight = viewport[ 3 ];
			ApplySize();
		}
		ShowStatus();

		const GLboolean blend = glIsEnabled( GL_BLEND ), scissor = glIsEnabled( GL_SCISSOR_TEST );
		glDisable( GL_BLEND );
		glDisable( GL_SCISSOR_TEST );
		if( page )
		{
			page->Touch();
			texture.Update( *page );
		}
		Draw();
		if( blend )
			glEnable( GL_BLEND );
		if( scissor )
			glEnable( GL_SCISSOR_TEST );
		return FF_SUCCESS;
	}

	FFResult DeInitGL() override
	{
		std::lock_guard< std::mutex > lock( mutex );
		texture.Release();
		shader.FreeGLResources();
		quad.Release();
		return FF_SUCCESS;
	}

	FFResult SetFloatParameter( unsigned int index, float value ) override
	{
		if( index >= NUM_PARAMS || index == LINK || !std::isfinite( value ) )
			return FF_FAIL;
		std::lock_guard< std::mutex > lock( mutex );
		const float before = values[ index ];
		values[ index ] = value;
		if( index == RESOLUTION || index == WIDTH || index == HEIGHT )
			ApplySize();
		const bool pressed = value > 0.5f && before <= 0.5f;
		if( index == CONTROL && pressed )
			Page().ShowControl();
		if( !page )
			return FF_SUCCESS;
		if( index == MUTE )
			page->SetMuted( value > 0.5f );
		else if( index == SCROLL && value != before )
			page->ScrollTo( std::min( std::max( value, 0.0f ), 1.0f ) );
		else if( pressed )
			switch( index )
			{
			case HOME: page->Home(); break;
			case BACK: page->Back(); break;
			case FORWARD: page->Forward(); break;
			case RELOAD: page->Reload(); break;
			case SCROLL_DOWN: page->ScrollBy( 0.8f ); break;
			case SCROLL_UP: page->ScrollBy( -0.8f ); break;
			}
		return FF_SUCCESS;
	}

	float GetFloatParameter( unsigned int index ) override
	{
		std::lock_guard< std::mutex > lock( mutex );
		return index < NUM_PARAMS ? values[ index ] : 0.0f;
	}

	FFResult SetTextParameter( unsigned int index, const char* value ) override
	{
		if( index != LINK )
			return FF_FAIL;
		std::lock_guard< std::mutex > lock( mutex );
		const std::string newLink = value ? value : "";
		if( newLink == link )
			return FF_SUCCESS;
		link = newLink;
		//halaman mulai dimuat sebelum clip diklik, supaya saat tampil sudah siap
		if( page || !link.empty() )
			Page().SetLink( link );
		return FF_SUCCESS;
	}

	char* GetTextParameter( unsigned int index ) override
	{
		if( index != LINK )
			return nullptr;
		std::lock_guard< std::mutex > lock( mutex );
		linkText = link;
		return &linkText[ 0 ];
	}

private:
	WebPage& Page()
	{
		if( !page )
		{
			page = WebPage::Create();
			page->SetMuted( values[ MUTE ] > 0.5f );
			ApplySize();
		}
		return *page;
	}

	void ApplySize()
	{
		if( !page )
			return;
		auto limit = []( float value ) { return (int)std::lround( std::min( std::max( value, MIN_SIZE ), MAX_SIZE ) ); };
		switch( std::lround( values[ RESOLUTION ] ) )
		{
		case PORTRAIT: page->SetSize( 1080, 1920 ); break;
		case COMPOSITION: page->SetSize( limit( (float)viewWidth ), limit( (float)viewHeight ) ); break;
		case CUSTOM: page->SetSize( limit( values[ WIDTH ] ), limit( values[ HEIGHT ] ) ); break;
		default: page->SetSize( 1920, 1080 );
		}
	}

	void ShowStatus()
	{
		std::string text = "Link", error;
		if( page )
			switch( page->Status( error ) )
			{
			case WebPage::LOADING: text = "Memuat..."; break;
			case WebPage::FAILED: text = "! " + error; break;
			default: break;
			}
		if( text != statusText )
			SetParamDisplayName( LINK, statusText = text, true );
	}

	void Draw()
	{
		const bool has = texture.id && texture.width > 0;
		ScopedShaderBinding shaderBinding( shader.GetGLID() );
		ScopedSamplerActivation sampler0( 0 );
		Scoped2DTextureBinding pageBinding( has ? texture.id : 0 );
		float areaW = 1.0f, areaH = 1.0f, cursorSize = 0.0f;
		WebCursor cursor;
		if( has )
		{
			const float ratio = (float)viewWidth / viewHeight * texture.height / texture.width;
			areaW = std::max( ratio, 1.0f );
			areaH = std::max( 1.0f / ratio, 1.0f );
			if( page && values[ CURSOR ] > 0.5f )
				cursor = page->Cursor();
			if( cursor.visible )
				cursorSize = 1.6f * std::max( std::min( texture.width, texture.height ) / 1080.0f, 0.6f );
		}
		shader.Set( "Page", 0 );
		shader.Set( "Area", areaW, areaH );
		shader.Set( "PageSize", (float)texture.width, (float)texture.height );
		shader.Set( "Cursor", cursor.x, cursor.y, cursorSize );
		shader.Set( "HasPage", has ? 1.0f : 0.0f );
		quad.Draw();
	}

	std::mutex mutex;
	float values[ NUM_PARAMS ] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1920.0f, 1080.0f, 0, 1.0f, 0 };
	std::string link, linkText, statusText = "Link";
	std::shared_ptr< WebPage > page;
	int viewWidth = 1920, viewHeight = 1080;

	FFGLShader shader;
	FFGLScreenQuad quad;
	WebTexture texture;
};

static CFFGLPluginInfo PluginInfo(
	PluginFactory< WMGZWeb >,
	"WZ02", "WMGZ_Web",
	2, 1, 0, 1,
	FF_SOURCE,
	"Halaman web dari link, bisa dikontrol. Built by WMGZ",
	"WMGZ_Web" );
