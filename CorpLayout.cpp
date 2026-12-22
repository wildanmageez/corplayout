#include "CorpLayout.h"
#include <algorithm>
#include <cmath>
using namespace ffglex;

//Dibangun dua kali: CorpLayout.dll (efek) dan CorpLayoutSource.dll (source, seukuran komposisi)
#ifdef CORP_SOURCE
static const bool IS_SOURCE = true;
#else
static const bool IS_SOURCE = false;
#endif

enum Param : FFUInt32 { PRESET, MARGIN, GAP, RADIUS, BORDER, SPEED, SRC_A, SRC_P, SRC_B, CLIP_SIZE, NUM_PARAMS };

//nilai pilihan sumber; jangan diubah urutannya karena tersimpan di komposisi
enum Source { SOURCE_NONE, SOURCE_CLIP, SOURCE_CAMERA, SOURCE_SPOUT = SOURCE_CAMERA + Camera::COUNT, NUM_SOURCES = SOURCE_SPOUT + SpoutInput::COUNT };

static const char* const roleNames[] = { "Cam A", "Presentasi", "Cam B" };

static CFFGLPluginInfo PluginInfo(
	PluginFactory< CorpLayout >,
	IS_SOURCE ? "CL02" : "CL01", IS_SOURCE ? "Corp Layout Src" : "Corp Layout",
	2, 1, 1, 2,
	IS_SOURCE ? FF_SOURCE : FF_EFFECT,
	"Layout livecam dan presentasi untuk event",
	"Corp Layout" );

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

//frame kamera -> RGB
static const char convertCode[] = R"(#version 410 core
uniform sampler2D Plane0, Plane1;
uniform vec2 Visible;//ukuran gambar dalam piksel
uniform int Format, BottomUp, FullRange, BT601;
in vec2 uv;
out vec4 fragColor;
void main()
{
	vec2 pixel = vec2( uv.x, BottomUp == 1 ? uv.y : 1.0 - uv.y ) * Visible;
	ivec2 at = ivec2( pixel );
	if( Format == 2 )
	{
		fragColor = vec4( texelFetch( Plane0, at, 0 ).rgb, 1.0 );
		return;
	}
	vec3 yuv;
	yuv.x = texelFetch( Plane0, at, 0 ).r;
	if( Format == 0 )
		yuv.yz = texture( Plane1, pixel * 0.5 / vec2( textureSize( Plane1, 0 ) ) ).rg;
	else
		yuv.yz = texture( Plane1, pixel * vec2( 0.5, 1.0 ) / vec2( textureSize( Plane1, 0 ) ) ).ga;
	yuv -= vec3( FullRange == 1 ? 0.0 : 16.0 / 255.0, 128.0 / 255.0, 128.0 / 255.0 );
	if( FullRange == 0 )
		yuv *= vec3( 255.0 / 219.0, 255.0 / 224.0, 255.0 / 224.0 );
	vec4 k = BT601 == 1 ? vec4( 1.402, 0.344136, 0.714136, 1.772 ) : vec4( 1.5748, 0.187324, 0.468124, 1.8556 );
	fragColor = vec4( clamp( vec3( yuv.x + k.x * yuv.z, yuv.x - k.y * yuv.y - k.z * yuv.z, yuv.x + k.w * yuv.y ), 0.0, 1.0 ), 1.0 );
}
)";

static const char fragmentCode[] = R"(#version 410 core
uniform sampler2D InputTexture, TexA, TexP, TexB;
uniform vec2 MaxUV;
uniform vec2 Size;
uniform vec4 BoxA, BoxP, BoxB;
uniform vec3 Alpha;
uniform float Radius, Border;
uniform int HasClip;
uniform ivec3 Kind;//0 warna, 1 clip, 2 kamera atau Spout, 3 tidak ada sinyal
uniform vec3 Aspect;
uniform vec2 ClipSize;//bagian clip yang berisi gambar
in vec2 uv;
out vec4 fragColor;

vec4 drawBox( vec4 base, vec4 box, int role, sampler2D tex, vec3 placeholder )
{
	float alpha = Alpha[ role ];
	if( alpha <= 0.001 )
		return base;
	vec2 halfSize = box.zw * Size * 0.5;
	vec2 p = uv * Size - ( box.xy * Size + halfSize );
	float r = min( Radius * Size.y, min( halfSize.x, halfSize.y ) );
	vec2 q = abs( p ) - halfSize + r;
	float d = length( max( q, 0.0 ) ) + min( max( q.x, q.y ), 0.0 ) - r;

	int kind = Kind[ role ];
	vec4 content = vec4( kind == 3 ? vec3( 0.06 ) : placeholder, 1.0 );
	if( kind == 1 || kind == 2 )
	{
		float ratio = halfSize.x / halfSize.y / Aspect[ role ];
		vec2 local = p / ( halfSize * 2.0 );
		//kamera dipotong supaya penuh, presentasi diperkecil supaya slide tidak terpotong
		if( ( ratio < 1.0 ) != ( role == 1 ) )
			local.x *= ratio;
		else
			local.y /= ratio;
		if( kind == 1 )
		{
			vec2 limit = ClipSize * 0.5 - 1.0 / Size;
			content = texture( InputTexture, ( clamp( local * ClipSize, -limit, limit ) + 0.5 ) * MaxUV );
		}
		else
			content = vec4( texture( tex, local + 0.5 ).rgb, 1.0 );
		//toleransi satu piksel supaya sumber 16:9 tidak bergaris hitam di tepi
		if( any( greaterThan( abs( local ) - 0.5, 1.0 / ( halfSize * 2.0 ) ) ) )
			content = vec4( 0.0, 0.0, 0.0, 1.0 );
	}
	float edge = smoothstep( -1.0, 0.0, d + Border * Size.y );
	if( Border > 0.0 )
		content = mix( content, vec4( 1.0 ), edge );

	float mask = ( 1.0 - smoothstep( -0.5, 0.5, d ) ) * alpha;
	return mix( base, content, mask );
}

void main()
{
	//latar = clip; versi source transparan supaya layer bawah terlihat
	vec4 color = HasClip == 1 ? texture( InputTexture, uv * MaxUV ) : vec4( 0.0 );
	color = drawBox( color, BoxA, 0, TexA, vec3( 0.15, 0.35, 0.7 ) );
	color = drawBox( color, BoxP, 1, TexP, vec3( 0.7, 0.15, 0.15 ) );
	color = drawBox( color, BoxB, 2, TexB, vec3( 0.15, 0.55, 0.3 ) );
	fragColor = color;
}
)";

CorpLayout::CorpLayout() :
	values{ 0.0f, 0.3f, 0.2f, 0.2f, 0.15f, 0.5f, 0.0f, 0.0f, 0.0f, 0.0f },
	box{}
{
	SetMinInputs( IS_SOURCE ? 0 : 1 );
	SetMaxInputs( IS_SOURCE ? 0 : 1 );

	const char* names[] = { "A + Presentasi + B", "A + Presentasi", "Presentasi + B",
							"A + B", "Full Presentasi", "Full Cam A", "Full Cam B" };
	SetOptionParamInfo( PRESET, "Preset", 7, 0.0f );
	for( unsigned int i = 0; i < 7; ++i )
		SetParamElementInfo( PRESET, i, names[ i ], (float)i );

	SetParamInfo( MARGIN, "Margin", FF_TYPE_STANDARD, values[ MARGIN ] );
	SetParamInfo( GAP, "Gap", FF_TYPE_STANDARD, values[ GAP ] );
	SetParamInfo( RADIUS, "Corner Radius", FF_TYPE_STANDARD, values[ RADIUS ] );
	SetParamInfo( BORDER, "Border", FF_TYPE_STANDARD, values[ BORDER ] );
	SetParamInfo( SPEED, "Transition Speed", FF_TYPE_STANDARD, values[ SPEED ] );

	for( unsigned int role = 0; role < 3; ++role )
	{
		SetOptionParamInfo( SRC_A + role, ( std::string( "Sumber " ) + roleNames[ role ] ).c_str(), IS_SOURCE ? NUM_SOURCES - 1 : NUM_SOURCES, 0.0f );
		unsigned int element = 0;
		for( int source = 0; source < NUM_SOURCES; ++source )
		{
			if( IS_SOURCE && source == SOURCE_CLIP )
				continue;
			const std::string name = source == SOURCE_NONE ? "Kosong (warna)" :
				source == SOURCE_CLIP ? "Clip Ini" :
				source < SOURCE_SPOUT ? "Kamera " + std::to_string( source - SOURCE_CAMERA + 1 ) :
				"Spout " + std::to_string( source - SOURCE_SPOUT + 1 );
			SetParamElementInfo( SRC_A + role, element++, name.c_str(), (float)source );
		}
	}
	if( !IS_SOURCE )
	{
		//harus sama dengan Auto Size di Resolume; video dianggap 16:9
		SetOptionParamInfo( CLIP_SIZE, "Auto Size Clip", 2, 0.0f );
		SetParamElementInfo( CLIP_SIZE, 0, "Fit", 0.0f );
		SetParamElementInfo( CLIP_SIZE, 1, "Stretch", 1.0f );
	}
}

FFResult CorpLayout::InitGL( const FFGLViewportStruct* vp )
{
	if( !shader.Compile( vertexCode, fragmentCode ) || !convertShader.Compile( vertexCode, convertCode ) || !quad.Initialise() )
	{
		DeInitGL();
		return FF_FAIL;
	}
	firstFrame = true;
	return CFFGLPlugin::InitGL( vp );
}

static void SetupTexture( GLuint& texture )
{
	if( texture == 0 )
		glGenTextures( 1, &texture );
	glBindTexture( GL_TEXTURE_2D, texture );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
}

//Unggah frame kamera terbaru dan ubah ke RGB. false = tidak ada sinyal.
bool CorpLayout::UpdateCamera( int slot, GLuint hostFbo )
{
	uint64_t serial = 0;
	const std::shared_ptr< const VideoFrame > frame = Camera::Get( slot ).Frame( serial );
	if( !frame )
		return false;
	CameraTexture& target = cameras[ slot ];
	if( target.rgba && target.serial == serial )
		return true;
	target.serial = serial;

	//simpan state milik Resolume
	GLint viewport[ 4 ], alignment, rowLength, unpackBuffer;
	glGetIntegerv( GL_VIEWPORT, viewport );
	glGetIntegerv( GL_UNPACK_ALIGNMENT, &alignment );
	glGetIntegerv( GL_UNPACK_ROW_LENGTH, &rowLength );
	glGetIntegerv( GL_PIXEL_UNPACK_BUFFER_BINDING, &unpackBuffer );
	const GLboolean blend = glIsEnabled( GL_BLEND ), scissor = glIsEnabled( GL_SCISSOR_TEST );
	glDisable( GL_BLEND );
	glDisable( GL_SCISSOR_TEST );
	glBindBuffer( GL_PIXEL_UNPACK_BUFFER, 0 );
	glPixelStorei( GL_UNPACK_ALIGNMENT, 1 );

	ScopedSamplerActivation sampler0( 0 );
	const uint8_t* data = frame->data.data();
	const int w = frame->width, h = frame->height, stride = frame->stride;
	const int skip = frame->bottomUp ? ( frame->rows - h ) * stride : 0;
	auto upload = [ & ]( GLuint& texture, GLint internal, int tw, int th, GLenum format, int bytes, const uint8_t* source ) {
		SetupTexture( texture );
		glPixelStorei( GL_UNPACK_ROW_LENGTH, stride / bytes );
		glTexImage2D( GL_TEXTURE_2D, 0, internal, tw, th, 0, format, GL_UNSIGNED_BYTE, source );
	};
	switch( frame->format )
	{
	case VideoFrame::NV12:
		upload( target.planes[ 0 ], GL_R8, w, h, GL_RED, 1, data );
		upload( target.planes[ 1 ], GL_RG8, ( w + 1 ) / 2, ( h + 1 ) / 2, GL_RG, 2, data + (size_t)stride * frame->rows );
		break;
	case VideoFrame::YUY2:
		upload( target.planes[ 0 ], GL_RG8, w, h, GL_RG, 2, data );
		upload( target.planes[ 1 ], GL_RGBA8, ( w + 1 ) / 2, h, GL_RGBA, 4, data );
		break;
	default:
		upload( target.planes[ 0 ], GL_RGBA8, w, h, GL_BGRA, 4, data + skip );
	}
	if( target.width != w || target.height != h || !target.fbo )
	{
		target.width = w;
		target.height = h;
		SetupTexture( target.rgba );
		glPixelStorei( GL_UNPACK_ROW_LENGTH, 0 );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
		if( !target.fbo )
			glGenFramebuffers( 1, &target.fbo );
		glBindFramebuffer( GL_FRAMEBUFFER, target.fbo );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.rgba, 0 );
	}
	glBindTexture( GL_TEXTURE_2D, 0 );
	glBindFramebuffer( GL_FRAMEBUFFER, target.fbo );
	glViewport( 0, 0, w, h );
	{
		ScopedShaderBinding binding( convertShader.GetGLID() );
		Scoped2DTextureBinding plane0( target.planes[ 0 ] );
		ScopedSamplerActivation sampler1( 1 );
		Scoped2DTextureBinding plane1( target.planes[ 1 ] );
		convertShader.Set( "Plane0", 0 );
		convertShader.Set( "Plane1", 1 );
		convertShader.Set( "Visible", (float)w, (float)h );
		convertShader.Set( "Format", (int)frame->format );
		convertShader.Set( "BottomUp", frame->bottomUp ? 1 : 0 );
		convertShader.Set( "FullRange", frame->fullRange ? 1 : 0 );
		convertShader.Set( "BT601", frame->bt601 ? 1 : 0 );
		quad.Draw();
	}

	glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
	glViewport( viewport[ 0 ], viewport[ 1 ], viewport[ 2 ], viewport[ 3 ] );
	glPixelStorei( GL_UNPACK_ALIGNMENT, alignment );
	glPixelStorei( GL_UNPACK_ROW_LENGTH, rowLength );
	glBindBuffer( GL_PIXEL_UNPACK_BUFFER, unpackBuffer );
	if( blend )
		glEnable( GL_BLEND );
	if( scissor )
		glEnable( GL_SCISSOR_TEST );
	return true;
}

CorpLayout::Picture CorpLayout::GetPicture( int source, GLuint hostFbo )
{
	Picture picture;
	if( source >= SOURCE_SPOUT )
	{
		std::unique_ptr< SpoutInput >& spout = spouts[ source - SOURCE_SPOUT ];
		if( !spout )
			spout.reset( new SpoutInput( source - SOURCE_SPOUT ) );
		if( spout->Update( hostFbo ) )
			picture = { spout->Texture(), spout->Width(), spout->Height() };
	}
	else if( source >= SOURCE_CAMERA )
	{
		const int slot = source - SOURCE_CAMERA;
		Camera::Get( slot ).Use();
		if( UpdateCamera( slot, hostFbo ) )
			picture = { cameras[ slot ].rgba, cameras[ slot ].width, cameras[ slot ].height };
	}
	return picture;
}

FFResult CorpLayout::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	const FFGLTextureStruct* clip = IS_SOURCE || pGL->numInputTextures < 1 ? nullptr : pGL->inputTextures[ 0 ];
	if( !IS_SOURCE && clip == nullptr )
		return FF_FAIL;

	GLint viewport[ 4 ];
	glGetIntegerv( GL_VIEWPORT, viewport );
	const float w = (float)viewport[ 2 ], h = (float)viewport[ 3 ];
	if( w < 1.0f || h < 1.0f )
		return FF_FAIL;

	const float my = values[ MARGIN ] * 0.1f, mx = my * h / w;
	const float gap = values[ GAP ] * 0.1f * h / w;
	const float fullW = 1.0f - 2.0f * mx, fullH = 1.0f - 2.0f * my;

	//target posisi tiap kotak; yang disembunyikan tetap di tempat terakhir lalu memudar
	float target[ 3 ][ 5 ];
	for( int i = 0; i < 3; ++i )
	{
		std::copy( box[ i ], box[ i ] + 5, target[ i ] );
		target[ i ][ 4 ] = 0.0f;
	}
	auto place = [ & ]( int i, float x, float bw, float bh ) {
		const float t[ 5 ] = { x, ( 1.0f - bh ) * 0.5f, bw, bh, 1.0f };
		std::copy( t, t + 5, target[ i ] );
	};

	const float side = 0.17f;
	const float cam = 0.28f;
	//lebar presentasi 16:9 setinggi komposisi, dalam skala 0..1
	const float pw169 = fullH * ( 16.0f / 9.0f ) * h / w;
	const float toHeight = w / h * 9.0f / 16.0f;
	const int preset = (int)std::lround( values[ PRESET ] );
	switch( preset )
	{
	case 1:
	case 2: {
		const bool camLeft = preset == 1;
		const float pw = std::min( pw169, fullW - cam - gap );
		const float ph = pw * toHeight;
		const float cw = fullW - pw - gap;
		place( camLeft ? 0 : 2, camLeft ? mx : mx + pw + gap, cw, ph );
		place( 1, camLeft ? mx + cw + gap : mx, pw, ph );
		break;
	}
	case 3: {
		const float half = ( fullW - gap ) * 0.5f;
		const float ph = std::min( half * toHeight, fullH );
		place( 0, mx, half, ph );
		place( 2, mx + half + gap, half, ph );
		break;
	}
	case 4: {
		const float pw = std::min( pw169, fullW );
		place( 1, ( 1.0f - pw ) * 0.5f, pw, pw * toHeight );
		break;
	}
	case 5: place( 0, mx, fullW, fullH ); break;
	case 6: place( 2, mx, fullW, fullH ); break;
	default: {
		const float pw = std::min( pw169, fullW - 2.0f * ( side + gap ) );
		const float ph = pw * toHeight;
		const float sw = ( fullW - pw - 2.0f * gap ) * 0.5f;
		place( 0, mx, sw, ph );
		place( 1, mx + sw + gap, pw, ph );
		place( 2, mx + sw + gap + pw + gap, sw, ph );
	}
	}

	const auto now = std::chrono::steady_clock::now();
	const float dt = std::chrono::duration< float >( now - lastFrame ).count();
	lastFrame = now;
	const float rate = 2.0f + values[ SPEED ] * 18.0f;
	const float k = firstFrame ? 1.0f : 1.0f - std::exp( -rate * dt );
	firstFrame = false;
	for( int i = 0; i < 3; ++i )
	{
		//kotak yang baru muncul langsung di posisinya
		const bool appearing = box[ i ][ 4 ] < 0.01f;
		for( int j = 0; j < 5; ++j )
			box[ i ][ j ] += ( target[ i ][ j ] - box[ i ][ j ] ) * ( appearing && j < 4 ? 1.0f : k );
	}

	//ambil gambar tiap sumber sekali saja, walaupun dipakai di beberapa kotak
	Picture pictures[ NUM_SOURCES ];
	bool fetched[ NUM_SOURCES ] = {};
	Picture picture[ 3 ];
	int kind[ 3 ];
	float aspect[ 3 ];
	const float video = 16.0f / 9.0f, screen = w / h;
	for( int role = 0; role < 3; ++role )
	{
		const int source = std::min( std::max( (int)std::lround( values[ SRC_A + role ] ), 0 ), NUM_SOURCES - 1 );
		std::string status;
		aspect[ role ] = video;
		if( source == SOURCE_NONE || source == SOURCE_CLIP )
			kind[ role ] = source == SOURCE_CLIP && clip ? 1 : 0;
		else
		{
			if( !fetched[ source ] )
				pictures[ source ] = GetPicture( source, pGL->HostFBO );
			fetched[ source ] = true;
			picture[ role ] = pictures[ source ];
			kind[ role ] = picture[ role ].texture ? 2 : 3;
			if( picture[ role ].texture )
				aspect[ role ] = (float)picture[ role ].width / picture[ role ].height;
			const std::string name = source >= SOURCE_SPOUT ? spouts[ source - SOURCE_SPOUT ]->Name() : Camera::Get( source - SOURCE_CAMERA ).Name();
			status = name.empty() ? ": tidak ditemukan" : ": " + name + ( picture[ role ].texture ? "" : " (tidak ada sinyal)" );
		}
		//nama perangkat tampil di judul parameter
		SetParamDisplayName( SRC_A + role, "Sumber " + std::string( roleNames[ role ] ) + status, true );
	}
	const bool fit = values[ CLIP_SIZE ] < 0.5f;

	ScopedShaderBinding shaderBinding( shader.GetGLID() );
	ScopedSamplerActivation sampler0( 0 );
	Scoped2DTextureBinding texture0( clip ? clip->Handle : 0 );
	ScopedSamplerActivation sampler1( 1 );
	Scoped2DTextureBinding texture1( picture[ 0 ].texture );
	ScopedSamplerActivation sampler2( 2 );
	Scoped2DTextureBinding texture2( picture[ 1 ].texture );
	ScopedSamplerActivation sampler3( 3 );
	Scoped2DTextureBinding texture3( picture[ 2 ].texture );

	shader.Set( "InputTexture", 0 );
	shader.Set( "TexA", 1 );
	shader.Set( "TexP", 2 );
	shader.Set( "TexB", 3 );
	if( clip )
	{
		const FFGLTexCoords maxUV = GetMaxGLTexCoords( *clip );
		shader.Set( "MaxUV", maxUV.s, maxUV.t );
	}
	shader.Set( "HasClip", clip ? 1 : 0 );
	glUniform3i( shader.FindUniform( "Kind" ), kind[ 0 ], kind[ 1 ], kind[ 2 ] );
	shader.Set( "Aspect", aspect[ 0 ], aspect[ 1 ], aspect[ 2 ] );
	shader.Set( "ClipSize", fit ? std::min( video / screen, 1.0f ) : 1.0f, fit ? std::min( screen / video, 1.0f ) : 1.0f );
	shader.Set( "Size", w, h );
	shader.Set( "BoxA", box[ 0 ][ 0 ], box[ 0 ][ 1 ], box[ 0 ][ 2 ], box[ 0 ][ 3 ] );
	shader.Set( "BoxP", box[ 1 ][ 0 ], box[ 1 ][ 1 ], box[ 1 ][ 2 ], box[ 1 ][ 3 ] );
	shader.Set( "BoxB", box[ 2 ][ 0 ], box[ 2 ][ 1 ], box[ 2 ][ 2 ], box[ 2 ][ 3 ] );
	shader.Set( "Alpha", box[ 0 ][ 4 ], box[ 1 ][ 4 ], box[ 2 ][ 4 ] );
	shader.Set( "Radius", values[ RADIUS ] * 0.15f );
	shader.Set( "Border", values[ BORDER ] * 0.02f );
	quad.Draw();
	return FF_SUCCESS;
}

FFResult CorpLayout::DeInitGL()
{
	for( CameraTexture& camera : cameras )
	{
		glDeleteTextures( 2, camera.planes );
		glDeleteTextures( 1, &camera.rgba );
		if( camera.fbo )
			glDeleteFramebuffers( 1, &camera.fbo );
		camera = CameraTexture();
	}
	for( std::unique_ptr< SpoutInput >& spout : spouts )
	{
		if( spout )
			spout->Release();
		spout.reset();
	}
	shader.FreeGLResources();
	convertShader.FreeGLResources();
	quad.Release();
	return FF_SUCCESS;
}

FFResult CorpLayout::SetFloatParameter( unsigned int index, float value )
{
	if( index >= NUM_PARAMS )
		return FF_FAIL;
	values[ index ] = value;
	return FF_SUCCESS;
}

float CorpLayout::GetFloatParameter( unsigned int index )
{
	return index < NUM_PARAMS ? values[ index ] : 0.0f;
}
