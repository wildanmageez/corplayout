//Plugin "WMGZ_Slides": menampilkan PDF dan PowerPoint sebagai slide.
#include <FFGLSDK.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <mutex>
#include "Clicker.h"
#include "SlideFile.h"
using namespace ffglex;
using Clock = std::chrono::steady_clock;

enum Param : FFUInt32
{
	FILE_PATH, NEXT, PREV, SLIDE, FIRST, BLACKOUT, RELOAD,
	FIT, TRANSITION, FADE_TIME,
	RED, GREEN, BLUE, ALPHA,
	CLICKER, PAIR,
	CREDIT, NUM_PARAMS
};
static const float MAX_SLIDE = 999.0f;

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

//warna keluar premultiplied
static const char fragmentCode[] = R"(#version 410 core
uniform sampler2D Slide, Old;
uniform vec2 Area;//ukuran layar dibanding slide
uniform vec4 Background;
uniform float HasSlide, Fade, Black;
in vec2 uv;
out vec4 fragColor;
void main()
{
	vec2 at = ( uv - 0.5 ) * Area + 0.5;
	bool inside = HasSlide > 0.5 && all( lessThanEqual( abs( at - 0.5 ), vec2( 0.5 ) ) );
	vec4 color = inside ? vec4( texture( Slide, vec2( at.x, 1.0 - at.y ) ).rgb, 1.0 ) : vec4( Background.rgb * Background.a, Background.a );
	if( Fade < 1.0 )
		color = mix( texture( Old, uv ), color, Fade );
	fragColor = mix( color, vec4( 0.0, 0.0, 0.0, 1.0 ), Black );
}
)";

class WMGZSlides : public CFFGLPlugin
{
public:
	WMGZSlides()
	{
		SetMinInputs( 0 );
		SetMaxInputs( 0 );
		//Resolume memotong nama parameter jadi 16 huruf. 16 huruf pertama tiap nama harus unik,
		//kalau tidak Resolume bisa crash saat dibuka.
		SetFileParamInfo( FILE_PATH, "File Slide", { "pdf", "pptx", "ppt", "ppsx", "pps", "pptm" }, "" );
		SetParamInfo( NEXT, "Next", FF_TYPE_EVENT, false );
		SetParamInfo( PREV, "Prev", FF_TYPE_EVENT, false );
		SetParamInfo( SLIDE, "Slide", FF_TYPE_INTEGER, values[ SLIDE ] );
		SetParamRange( SLIDE, 1.0f, MAX_SLIDE );
		SetParamInfo( FIRST, "Slide Pertama", FF_TYPE_EVENT, false );
		SetParamInfo( BLACKOUT, "Blackout", FF_TYPE_BOOLEAN, false );
		SetParamInfo( RELOAD, "Reload", FF_TYPE_EVENT, false );
		SetOptionParamInfo( FIT, "Ukuran", 3, 0.0f );
		SetParamElementInfo( FIT, 0, "Fit", 0.0f );
		SetParamElementInfo( FIT, 1, "Fill", 1.0f );
		SetParamElementInfo( FIT, 2, "Stretch", 2.0f );
		SetOptionParamInfo( TRANSITION, "Transisi", 2, values[ TRANSITION ] );
		SetParamElementInfo( TRANSITION, 0, "Cut", 0.0f );
		SetParamElementInfo( TRANSITION, 1, "Fade", 1.0f );
		SetParamInfo( FADE_TIME, "Durasi Fade (s)", FF_TYPE_STANDARD, values[ FADE_TIME ] );
		SetParamRange( FADE_TIME, 0.1f, 5.0f );
		SetParamInfo( RED, "Latar", FF_TYPE_RED, 0.0f );
		SetParamInfo( GREEN, "Latar Hijau", FF_TYPE_GREEN, 0.0f );
		SetParamInfo( BLUE, "Latar Biru", FF_TYPE_BLUE, 0.0f );
		SetParamInfo( ALPHA, "Latar Alpha", FF_TYPE_ALPHA, 0.0f );
		SetParamInfo( CLICKER, "Clicker", FF_TYPE_BOOLEAN, false );
		SetParamInfo( PAIR, "Pasang Clicker", FF_TYPE_EVENT, false );
		SetParamInfo( CREDIT, "Built by WMGZ", FF_TYPE_EVENT, false );
		//nama asli di atas tidak diubah supaya komposisi lama tetap terbaca. Yang tampil adalah nama ini.
		SetParamDisplayName( FILE_PATH, fileText, false );
		SetParamDisplayName( FIRST, "First Slide", false );
		SetParamDisplayName( FIT, "Size", false );
		SetParamDisplayName( TRANSITION, "Transition", false );
		SetParamDisplayName( FADE_TIME, "Fade Time (s)", false );
		SetParamDisplayName( RED, "Background", false );
		SetParamDisplayName( GREEN, "Background G", false );
		SetParamDisplayName( BLUE, "Background B", false );
		SetParamDisplayName( ALPHA, "Background A", false );
		SetParamDisplayName( PAIR, pairText, false );
	}

	~WMGZSlides() override
	{
		CloseFile( active );
		CloseFile( pending );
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
		}
		return CFFGLPlugin::InitGL( vp );
	}

	FFResult ProcessOpenGL( ProcessOpenGLStruct* pGL ) override
	{
		GLint viewport[ 4 ];
		glGetIntegerv( GL_VIEWPORT, viewport );
		if( viewport[ 2 ] < 1 || viewport[ 3 ] < 1 )
			return FF_FAIL;
		std::lock_guard< std::mutex > lock( mutex );
		viewWidth = viewport[ 2 ];
		viewHeight = viewport[ 3 ];
		const auto now = Clock::now();
		TakePending();
		//clip yang tidak tampil tidak dirender, jadi jeda panjang = clip baru saja diklik
		const float dt = std::chrono::duration< float >( now - lastFrame ).count();
		const bool resumed = dt > 0.5f;
		lastFrame = now;
		ReadClicker( resumed );
		ShowStatus();

		const GLboolean blend = glIsEnabled( GL_BLEND ), scissor = glIsEnabled( GL_SCISSOR_TEST );
		glDisable( GL_BLEND );
		glDisable( GL_SCISSOR_TEST );

		if( clear )
		{
			clear = false;
			shown = nullptr;
			fade = 1.0f;
		}
		const Texture* const next = Upload();
		const bool fades = std::lround( values[ TRANSITION ] ) == 1;
		const float step = fades ? dt / std::max( values[ FADE_TIME ], 0.05f ) : 1.0f;
		const float blackGoal = values[ BLACKOUT ] > 0.5f ? 1.0f : 0.0f;
		if( resumed )
		{
			fade = 1.0f;
			black = blackGoal;
		}
		else
		{
			fade = std::min( fade + step, 1.0f );
			black = blackGoal > black ? std::min( black + step, blackGoal ) : std::max( black - step, blackGoal );
		}
		if( next && next != shown )
		{
			//gambar ulang dengan ukuran lain bukan pergantian slide
			const bool change = shown && ( shown->file != next->file || shown->page != next->page );
			if( change && fades && !resumed )
			{
				//yang sedang tampil disimpan dulu, jadi klik cepat pun tetap halus
				if( PrepareSnapshot( viewWidth, viewHeight ) )
				{
					Draw( spare, viewWidth, viewHeight, 0, 0, 0.0f );
					std::swap( spare, snapshot );
					fade = 0.0f;
				}
			}
			else if( change )
				fade = 1.0f;
			shown = next;
		}
		Target host = { 0, pGL->HostFBO, 0, 0 };
		Draw( host, viewport[ 2 ], viewport[ 3 ], viewport[ 0 ], viewport[ 1 ], black );

		if( blend )
			glEnable( GL_BLEND );
		if( scissor )
			glEnable( GL_SCISSOR_TEST );
		return FF_SUCCESS;
	}

	FFResult DeInitGL() override
	{
		std::lock_guard< std::mutex > lock( mutex );
		for( Texture& texture : textures )
		{
			if( texture.id )
				glDeleteTextures( 1, &texture.id );
			texture = Texture();
		}
		for( Target* target : { &snapshot, &spare } )
		{
			if( target->texture )
				glDeleteTextures( 1, &target->texture );
			if( target->fbo )
				glDeleteFramebuffers( 1, &target->fbo );
			*target = Target();
		}
		shown = nullptr;
		fade = 1.0f;
		shader.FreeGLResources();
		quad.Release();
		return FF_SUCCESS;
	}

	FFResult SetFloatParameter( unsigned int index, float value ) override
	{
		if( index >= NUM_PARAMS || index == FILE_PATH || !std::isfinite( value ) )
			return FF_FAIL;
		std::lock_guard< std::mutex > lock( mutex );
		if( index == SLIDE )
		{
			//Resolume bisa mengirim balik nomor yang baru kita laporkan, dan itu bukan perintah pindah slide
			const auto now = Clock::now();
			const int number = (int)std::lround( std::min( std::max( value, 1.0f ), MAX_SLIDE ) );
			while( !reports.empty() && now - reports.front().second > std::chrono::seconds( 1 ) )
				reports.pop_front();
			for( const auto& report : reports )
				if( report.first == number )
					return FF_SUCCESS;
			SetPage( number - 1, false );
			return FF_SUCCESS;
		}
		const bool pressed = value > 0.5f && values[ index ] <= 0.5f && !path.empty();
		if( index == PAIR && value > 0.5f && values[ index ] <= 0.5f )
		{
			Clicker::Get().Start();
			Clicker::Get().Pair();
		}
		if( index == CLICKER && value > 0.5f )
			Clicker::Get().Start();
		values[ index ] = value;
		if( pressed && index == NEXT )
			SetPage( page + 1, true );
		else if( pressed && index == PREV )
			SetPage( page - 1, true );
		else if( pressed && index == FIRST )
			SetPage( 0, true );
		else if( pressed && index == RELOAD )
			//ganti file yang belum selesai tetap berarti mulai dari slide 1
			OpenFile( true, pending && restart );
		else if( index == FIT )
			Request();
		return FF_SUCCESS;
	}

	float GetFloatParameter( unsigned int index ) override
	{
		std::lock_guard< std::mutex > lock( mutex );
		return index < NUM_PARAMS ? values[ index ] : 0.0f;
	}

	FFResult SetTextParameter( unsigned int index, const char* value ) override
	{
		if( index != FILE_PATH )
			return FF_FAIL;
		std::lock_guard< std::mutex > lock( mutex );
		const std::string newPath = value ? value : "";
		if( newPath == path )
			return FF_SUCCESS;
		//file pertama bisa datang dari komposisi yang dimuat, jadi nomor slidenya dipertahankan
		const bool first = path.empty();
		path = newPath;
		if( path.empty() )
		{
			CloseFile( active );
			CloseFile( pending );
			error.clear();
			clear = true;
			SetPage( 0, true );
		}
		else
			OpenFile( false, !first );
		return FF_SUCCESS;
	}

	char* GetTextParameter( unsigned int index ) override
	{
		if( index != FILE_PATH )
			return nullptr;
		std::lock_guard< std::mutex > lock( mutex );
		pathText = path;
		return &pathText[ 0 ];
	}

private:
	struct Target
	{
		GLuint texture = 0, fbo = 0;
		int width = 0, height = 0;
		Target() = default;
		Target( GLuint texture, GLuint fbo, int width, int height ) : texture( texture ), fbo( fbo ), width( width ), height( height ) {}
	};
	struct Texture
	{
		GLuint id = 0;
		int width = 0, height = 0, rows = 0;//rows = baris yang sudah terkirim ke GPU
		unsigned int file = 0;//nomor file yang dibuka
		int page = -1;
		float aspect = 1.0f;
		std::shared_ptr< const SlideImage > image;
	};

	static void CloseFile( std::shared_ptr< SlideFile >& file )
	{
		if( file )
			file->Close();
		file.reset();
	}

	void OpenFile( bool fresh, bool fromStart )
	{
		CloseFile( pending );
		error.clear();
		restart = fromStart;
		pending = SlideFile::Open( path, fresh );
		Request();
	}

	//file baru baru dipakai setelah benar-benar terbuka. Sampai saat itu yang lama tetap tampil.
	void TakePending()
	{
		if( !pending )
			return;
		const SlideFile::State state = pending->Status();
		if( state == SlideFile::FAILED )
		{
			error = pending->Error();
			CloseFile( pending );
		}
		else if( state == SlideFile::READY )
		{
			CloseFile( active );
			active = std::move( pending );
			++activeId;
			pending.reset();
			SetPage( restart ? 0 : page, true );
		}
	}

	//byUs = Resolume belum tahu nomor barunya
	void SetPage( int newPage, bool byUs )
	{
		const int last = active ? active->Pages() - 1 : (int)MAX_SLIDE - 1;
		const int limited = std::max( 0, std::min( newPage, last ) );
		page = limited;
		if( byUs || limited != newPage )
			if( values[ SLIDE ] != (float)( page + 1 ) || limited != newPage )
			{
				reports.push_back( { page + 1, Clock::now() } );
				RaiseParamEvent( SLIDE, FF_EVENT_FLAG_VALUE );
			}
		values[ SLIDE ] = (float)( page + 1 );
		Request();
	}

	std::vector< int > Wanted( SlideFile& file, int at ) const
	{
		std::vector< int > out = { at };
		if( file.Pages() == 0 || at + 1 < file.Pages() )
			out.push_back( at + 1 );
		if( at > 0 )
			out.push_back( at - 1 );
		return out;
	}

	void Request()
	{
		const SlideFit fit = (SlideFit)std::min( std::max( (int)std::lround( values[ FIT ] ), 0 ), 2 );
		if( active )
			active->Want( Wanted( *active, page ), viewWidth, viewHeight, fit );
		if( pending )
			pending->Want( Wanted( *pending, restart ? 0 : page ), viewWidth, viewHeight, fit );
	}

	//Dipanggil saat render, jadi hanya clip yang sedang tampil yang ikut clicker.
	void ReadClicker( bool resumed )
	{
		const std::vector< Click > clicks = Clicker::Get().Read( clickSerial );
		//klik saat clip ini belum tampil bukan untuk clip ini
		if( resumed || values[ CLICKER ] <= 0.5f || path.empty() )
			return;
		for( Click click : clicks )
		{
			if( click == CLICK_BLACK )
			{
				values[ BLACKOUT ] = values[ BLACKOUT ] > 0.5f ? 0.0f : 1.0f;
				RaiseParamEvent( BLACKOUT, FF_EVENT_FLAG_VALUE );
			}
			else
				SetPage( page + ( click == CLICK_NEXT ? 1 : -1 ), true );
		}
	}

	void ShowStatus()
	{
		const Clicker::State state = Clicker::Get().Status();
		const std::string clicker = Clicker::Get().Failed() ? "! Clicker failed" : "Clicker";
		if( clicker != clickerText )
			SetParamDisplayName( CLICKER, clickerText = clicker, true );
		const std::string pair = state == Clicker::WAITING ? "Press clicker.." : state == Clicker::PAIRED ? "Change Clicker" : "Pair Clicker";
		if( pair != pairText )
			SetParamDisplayName( PAIR, pairText = pair, true );
		std::string file = "Slide File";
		if( pending )
			file = pending->Status() == SlideFile::CONVERTING ? "PPT to PDF " + std::to_string( (int)pending->Seconds() ) + "s" : "Opening...";
		else if( !error.empty() )
			file = "! " + error;
		if( file != fileText )
			SetParamDisplayName( FILE_PATH, fileText = file, true );
		const std::string slide = active ? "Slide /" + std::to_string( active->Pages() ) : "Slide";
		if( slide != slideText )
			SetParamDisplayName( SLIDE, slideText = slide, true );
	}

	//Mengirim gambar ke GPU. Hasilnya slide yang diminta kalau sudah siap.
	const Texture* Upload()
	{
		if( !active )
			return nullptr;
		Request();
		GLint alignment, rowLength, skipRows, skipPixels, unpackBuffer, bound;
		glGetIntegerv( GL_UNPACK_ALIGNMENT, &alignment );
		glGetIntegerv( GL_UNPACK_ROW_LENGTH, &rowLength );
		glGetIntegerv( GL_UNPACK_SKIP_ROWS, &skipRows );
		glGetIntegerv( GL_UNPACK_SKIP_PIXELS, &skipPixels );
		glGetIntegerv( GL_PIXEL_UNPACK_BUFFER_BINDING, &unpackBuffer );
		glGetIntegerv( GL_TEXTURE_BINDING_2D, &bound );
		glBindBuffer( GL_PIXEL_UNPACK_BUFFER, 0 );
		glPixelStorei( GL_UNPACK_ALIGNMENT, 4 );
		glPixelStorei( GL_UNPACK_ROW_LENGTH, 0 );
		glPixelStorei( GL_UNPACK_SKIP_ROWS, 0 );
		glPixelStorei( GL_UNPACK_SKIP_PIXELS, 0 );

		const std::vector< int > wanted = Wanted( *active, page );
		const Texture* result = nullptr;
		size_t budget = 8 << 20;//untuk slide yang belum tampil, supaya render tidak tersendat
		for( int want : wanted )
		{
			const std::shared_ptr< const SlideImage > image = active->Image( want );
			if( !image )
				continue;
			Texture* texture = nullptr;
			for( Texture& t : textures )
				if( t.image == image )
					texture = &t;
			if( !texture )
			{
				for( Texture& t : textures )
					if( &t != shown && ( t.file != activeId || std::find( wanted.begin(), wanted.end(), t.page ) == wanted.end() || t.page == want ) )
						texture = &t;
				if( !texture )
					continue;
				Allocate( *texture, *image );
				texture->image = image;
				texture->file = activeId;
				texture->page = want;
				texture->aspect = image->aspect;
				texture->rows = 0;
			}
			if( texture->rows < image->height )
			{
				const size_t stride = (size_t)image->width * 4;
				int rows = image->height - texture->rows;
				if( want != page )
				{
					rows = std::min( rows, (int)( budget / stride ) );
					budget -= rows * stride;
				}
				if( rows > 0 )
				{
					glBindTexture( GL_TEXTURE_2D, texture->id );
					glTexSubImage2D( GL_TEXTURE_2D, 0, 0, texture->rows, image->width, rows, GL_BGRA, GL_UNSIGNED_BYTE, image->data.data() + texture->rows * stride );
					texture->rows += rows;
				}
			}
			if( want == page && texture->rows == image->height )
				result = texture;
		}

		glBindTexture( GL_TEXTURE_2D, bound );
		glPixelStorei( GL_UNPACK_ALIGNMENT, alignment );
		glPixelStorei( GL_UNPACK_ROW_LENGTH, rowLength );
		glPixelStorei( GL_UNPACK_SKIP_ROWS, skipRows );
		glPixelStorei( GL_UNPACK_SKIP_PIXELS, skipPixels );
		glBindBuffer( GL_PIXEL_UNPACK_BUFFER, unpackBuffer );
		return result;
	}

	static void Allocate( Texture& texture, const SlideImage& image )
	{
		if( texture.id && texture.width == image.width && texture.height == image.height )
			return;
		if( !texture.id )
			glGenTextures( 1, &texture.id );
		texture.width = image.width;
		texture.height = image.height;
		SetupTexture( texture.id, image.width, image.height );
	}

	static void SetupTexture( GLuint id, int width, int height )
	{
		glBindTexture( GL_TEXTURE_2D, id );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_BGRA, GL_UNSIGNED_BYTE, nullptr );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	}

	bool PrepareSnapshot( int width, int height )
	{
		if( spare.texture && spare.width == width && spare.height == height )
			return true;
		GLint bound, framebuffer;
		glGetIntegerv( GL_TEXTURE_BINDING_2D, &bound );
		glGetIntegerv( GL_FRAMEBUFFER_BINDING, &framebuffer );
		if( !spare.texture )
			glGenTextures( 1, &spare.texture );
		if( !spare.fbo )
			glGenFramebuffers( 1, &spare.fbo );
		SetupTexture( spare.texture, width, height );
		glBindTexture( GL_TEXTURE_2D, bound );
		glBindFramebuffer( GL_FRAMEBUFFER, spare.fbo );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, spare.texture, 0 );
		const bool ok = glCheckFramebufferStatus( GL_FRAMEBUFFER ) == GL_FRAMEBUFFER_COMPLETE;
		glBindFramebuffer( GL_FRAMEBUFFER, framebuffer );
		spare.width = ok ? width : 0;
		spare.height = height;
		return ok;
	}

	void Draw( const Target& target, int width, int height, int x, int y, float blackness )
	{
		GLint framebuffer, viewport[ 4 ];
		glGetIntegerv( GL_FRAMEBUFFER_BINDING, &framebuffer );
		glGetIntegerv( GL_VIEWPORT, viewport );
		{
			ScopedShaderBinding shaderBinding( shader.GetGLID() );
			ScopedSamplerActivation sampler0( 0 );
			Scoped2DTextureBinding slideBinding( shown ? shown->id : 0 );
			ScopedSamplerActivation sampler1( 1 );
			Scoped2DTextureBinding oldBinding( fade < 1.0f ? snapshot.texture : 0 );
			float areaW = 1.0f, areaH = 1.0f;
			const long fit = std::lround( values[ FIT ] );
			if( shown && fit != FIT_STRETCH )
			{
				//lebih dari 1 = ada sisi kosong, kurang dari 1 = terpotong
				const float ratio = (float)width / height / shown->aspect;
				areaW = fit == FIT_FILL ? std::min( ratio, 1.0f ) : std::max( ratio, 1.0f );
				areaH = fit == FIT_FILL ? std::min( 1.0f / ratio, 1.0f ) : std::max( 1.0f / ratio, 1.0f );
			}
			shader.Set( "Slide", 0 );
			shader.Set( "Old", 1 );
			shader.Set( "Area", areaW, areaH );
			shader.Set( "Background", values[ RED ], values[ GREEN ], values[ BLUE ], values[ ALPHA ] );
			shader.Set( "HasSlide", shown ? 1.0f : 0.0f );
			shader.Set( "Fade", fade );
			shader.Set( "Black", blackness );
			glBindFramebuffer( GL_FRAMEBUFFER, target.fbo );
			glViewport( x, y, width, height );
			quad.Draw();
		}
		glBindFramebuffer( GL_FRAMEBUFFER, framebuffer );
		glViewport( viewport[ 0 ], viewport[ 1 ], viewport[ 2 ], viewport[ 3 ] );
	}

	std::mutex mutex;
	float values[ NUM_PARAMS ] = { 0, 0, 0, 1.0f, 0, 0, 0, 0, 1.0f, 0.5f, 0, 0, 0, 0, 0, 0, 0 };
	std::string path, pathText, error, fileText = "Slide File", slideText = "Slide", clickerText = "Clicker", pairText = "Pair Clicker";
	uint64_t clickSerial = 0;
	std::shared_ptr< SlideFile > active, pending;
	bool restart = false, clear = false;
	int page = 0;
	unsigned int activeId = 0;
	int viewWidth = 1920, viewHeight = 1080;
	std::deque< std::pair< int, Clock::time_point > > reports;

	FFGLShader shader;
	FFGLScreenQuad quad;
	Texture textures[ 5 ];
	const Texture* shown = nullptr;
	Target snapshot, spare;
	float fade = 1.0f, black = 0.0f;
	Clock::time_point lastFrame;
};

static CFFGLPluginInfo PluginInfo(
	PluginFactory< WMGZSlides >,
	"WZ01", "WMGZ_Slides",
	2, 1, 1, 1,
	FF_SOURCE,
	"PDF and PowerPoint as slides. Built by WMGZ",
	"WMGZ_Slides" );
