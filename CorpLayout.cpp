#include "CorpLayout.h"
#include <algorithm>
#include <atomic>
#include <cmath>
using namespace ffglex;

enum Param : FFUInt32 { PRESET, MARGIN, GAP, RADIUS, BORDER, SPEED, FILL_CLIP, ROLE, CLIP_SIZE, SYNC, NUM_PARAMS };
enum Role { ROLE_PREVIEW, ROLE_CAM_A, ROLE_PRESENTATION, ROLE_CAM_B };

//Preset..Transition Speed dipakai bersama oleh semua layer yang Sinkron-nya aktif
static const unsigned int NUM_SHARED = SPEED + 1;
static std::atomic< float > shared[ NUM_SHARED ] = { { 0.0f }, { 0.3f }, { 0.2f }, { 0.2f }, { 0.15f }, { 0.5f } };

static CFFGLPluginInfo PluginInfo(
	PluginFactory< CorpLayout >,
	"CL01", "Corp Layout",
	2, 1, 1, 1,
	FF_EFFECT,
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

static const char fragmentCode[] = R"(#version 410 core
uniform sampler2D InputTexture;
uniform vec2 MaxUV;
uniform vec2 Size;
uniform vec4 BoxA, BoxP, BoxB;
uniform vec3 Alpha;
uniform float Radius, Border;
uniform int FillClip, Role;
uniform vec2 SrcSize;//bagian frame yang berisi gambar
uniform float SrcAspect;
in vec2 uv;
out vec4 fragColor;

vec4 drawBox( vec4 base, vec4 box, float alpha, vec3 placeholder )
{
	if( alpha <= 0.001 )
		return base;
	vec2 halfSize = box.zw * Size * 0.5;
	vec2 p = uv * Size - ( box.xy * Size + halfSize );
	float r = min( Radius * Size.y, min( halfSize.x, halfSize.y ) );
	vec2 q = abs( p ) - halfSize + r;
	float d = length( max( q, 0.0 ) ) + min( max( q.x, q.y ), 0.0 ) - r;

	vec4 content = vec4( placeholder, 1.0 );
	if( FillClip == 1 )
	{
		//crop tengah supaya gambar tidak gepeng
		float ratio = halfSize.x / halfSize.y / SrcAspect;
		vec2 scale = ratio < 1.0 ? vec2( ratio, 1.0 ) : vec2( 1.0, 1.0 / ratio );
		vec2 local = p / ( halfSize * 2.0 );
		vec2 limit = SrcSize * 0.5 - 1.0 / Size;
		vec2 src = clamp( local * scale * SrcSize, -limit, limit ) + 0.5;
		content = texture( InputTexture, src * MaxUV );
	}
	float edge = smoothstep( -1.0, 0.0, d + Border * Size.y );
	if( Border > 0.0 )
		content = mix( content, vec4( 1.0 ), edge );

	float mask = ( 1.0 - smoothstep( -0.5, 0.5, d ) ) * alpha;
	return mix( base, content, mask );
}

void main()
{
	if( Role > 0 )
	{
		//satu kotak saja, di luarnya transparan supaya layer bawah terlihat
		vec4 box = Role == 1 ? BoxA : Role == 2 ? BoxP : BoxB;
		fragColor = drawBox( vec4( 0.0 ), box, Alpha[ Role - 1 ], vec3( 0.0 ) );
		return;
	}
	vec4 color = texture( InputTexture, uv * MaxUV );//background = clip
	color = drawBox( color, BoxA, Alpha.x, vec3( 0.15, 0.35, 0.7 ) );
	color = drawBox( color, BoxP, Alpha.y, vec3( 0.7, 0.15, 0.15 ) );
	color = drawBox( color, BoxB, Alpha.z, vec3( 0.15, 0.55, 0.3 ) );
	fragColor = color;
}
)";

CorpLayout::CorpLayout() :
	values{ 0.0f, 0.3f, 0.2f, 0.2f, 0.15f, 0.5f, 0.0f, 0.0f, 0.0f, 1.0f },
	box{}
{
	SetMinInputs( 1 );
	SetMaxInputs( 1 );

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
	SetParamInfo( FILL_CLIP, "Isi Kotak dengan Clip", FF_TYPE_BOOLEAN, false );

	const char* roles[] = { "Preview 3 Kotak", "Cam A", "Presentasi", "Cam B" };
	SetOptionParamInfo( ROLE, "Peran Layer", 4, 0.0f );
	for( unsigned int i = 0; i < 4; ++i )
		SetParamElementInfo( ROLE, i, roles[ i ], (float)i );
	//harus sama dengan Auto Size di Resolume; sumber dianggap 16:9
	SetOptionParamInfo( CLIP_SIZE, "Auto Size Clip", 2, 0.0f );
	SetParamElementInfo( CLIP_SIZE, 0, "Fit", 0.0f );
	SetParamElementInfo( CLIP_SIZE, 1, "Stretch", 1.0f );
	SetParamInfo( SYNC, "Sinkron Antar Layer", FF_TYPE_BOOLEAN, true );
}

FFResult CorpLayout::InitGL( const FFGLViewportStruct* vp )
{
	if( !shader.Compile( vertexCode, fragmentCode ) || !quad.Initialise() )
	{
		DeInitGL();
		return FF_FAIL;
	}
	firstFrame = true;
	return CFFGLPlugin::InitGL( vp );
}

FFResult CorpLayout::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	if( pGL->numInputTextures < 1 || pGL->inputTextures[ 0 ] == nullptr )
		return FF_FAIL;

	if( values[ SYNC ] > 0.5f )
		for( unsigned int i = 0; i < NUM_SHARED; ++i )
		{
			const float v = shared[ i ].load();
			if( v != values[ i ] )
			{
				values[ i ] = v;
				RaiseParamEvent( i, FF_EVENT_FLAG_VALUE );//perbarui tampilan di Resolume
			}
		}

	GLint viewport[ 4 ];
	glGetIntegerv( GL_VIEWPORT, viewport );
	const float w = (float)viewport[ 2 ], h = (float)viewport[ 3 ];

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

	const int role = (int)std::lround( values[ ROLE ] );
	const float aspect = w / h, video = 16.0f / 9.0f;
	const bool fit = role != ROLE_PREVIEW && values[ CLIP_SIZE ] < 0.5f;

	ScopedShaderBinding shaderBinding( shader.GetGLID() );
	ScopedSamplerActivation sampler( 0 );
	Scoped2DTextureBinding texture( pGL->inputTextures[ 0 ]->Handle );
	const FFGLTexCoords maxUV = GetMaxGLTexCoords( *pGL->inputTextures[ 0 ] );

	shader.Set( "InputTexture", 0 );
	shader.Set( "MaxUV", maxUV.s, maxUV.t );
	shader.Set( "Size", w, h );
	shader.Set( "BoxA", box[ 0 ][ 0 ], box[ 0 ][ 1 ], box[ 0 ][ 2 ], box[ 0 ][ 3 ] );
	shader.Set( "BoxP", box[ 1 ][ 0 ], box[ 1 ][ 1 ], box[ 1 ][ 2 ], box[ 1 ][ 3 ] );
	shader.Set( "BoxB", box[ 2 ][ 0 ], box[ 2 ][ 1 ], box[ 2 ][ 2 ], box[ 2 ][ 3 ] );
	shader.Set( "Alpha", box[ 0 ][ 4 ], box[ 1 ][ 4 ], box[ 2 ][ 4 ] );
	shader.Set( "Radius", values[ RADIUS ] * 0.15f );
	shader.Set( "Border", values[ BORDER ] * 0.02f );
	shader.Set( "FillClip", role != ROLE_PREVIEW || values[ FILL_CLIP ] > 0.5f ? 1 : 0 );
	shader.Set( "Role", role );
	shader.Set( "SrcAspect", role == ROLE_PREVIEW ? aspect : video );
	shader.Set( "SrcSize", fit ? std::min( video / aspect, 1.0f ) : 1.0f, fit ? std::min( aspect / video, 1.0f ) : 1.0f );
	quad.Draw();
	return FF_SUCCESS;
}

FFResult CorpLayout::DeInitGL()
{
	shader.FreeGLResources();
	quad.Release();
	return FF_SUCCESS;
}

FFResult CorpLayout::SetFloatParameter( unsigned int index, float value )
{
	if( index >= NUM_PARAMS )
		return FF_FAIL;
	const bool changed = values[ index ] != value;
	values[ index ] = value;
	if( changed && index < NUM_SHARED && values[ SYNC ] > 0.5f )
		shared[ index ] = value;
	return FF_SUCCESS;
}

float CorpLayout::GetFloatParameter( unsigned int index )
{
	return index < NUM_PARAMS ? values[ index ] : 0.0f;
}
