//Plugin "WMGZ_KirimLayer": mengirim gambar layer atau clip ini ke kotak di WMGZ_Layouter.
#include <FFGLSDK.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include "Inputs.h"
using namespace ffglex;

enum Param : FFUInt32 { SLOT, AREA, HIDE, FADE_TIME, CREDIT, NUM_PARAMS };
enum Area { AREA_CENTER, AREA_FULL, AREA_STRETCHED };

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
uniform vec2 MaxUV, Area;
uniform float Gain;
uniform sampler2D OldTexture;//gambar clip sebelumnya
uniform vec2 OldArea;
uniform float Fade;//1 = hanya gambar baru
in vec2 uv;
out vec4 fragColor;
void main()
{
	fragColor = texture( InputTexture, ( ( uv - 0.5 ) * Area + 0.5 ) * MaxUV ) * Gain;
	if( Fade < 1.0 )
	{
		vec2 at = ( uv - 0.5 ) * OldArea + 0.5;
		vec4 old = any( greaterThan( abs( at - 0.5 ), vec2( 0.5001 ) ) ) ? vec4( 0.0 ) : texture( OldTexture, at );
		fragColor = mix( old, fragColor, Fade );
	}
}
)";

class LayerSender : public CFFGLPlugin
{
public:
	LayerSender()
	{
		SetMinInputs( 1 );
		SetMaxInputs( 1 );
		SetOptionParamInfo( SLOT, "Kirim ke", SLOTS, 0.0f );
		for( unsigned int i = 0; i < (unsigned int)SLOTS; ++i )
			SetParamElementInfo( SLOT, i, ( "Layer " + std::to_string( i + 1 ) ).c_str(), (float)i );
		SetOptionParamInfo( AREA, "Bagian yang Dikirim", 3, 0.0f );
		SetParamElementInfo( AREA, 0, "16:9 Center (Fit clip)", 0.0f );
		SetParamElementInfo( AREA, 1, "Full Screen", 1.0f );
		SetParamElementInfo( AREA, 2, "16:9 Stretched (Stretch clip)", 2.0f );
		SetParamInfo( HIDE, "Sembunyikan Layer Asli", FF_TYPE_BOOLEAN, true );
		SetParamInfo( FADE_TIME, "Durasi Transisi (detik)", FF_TYPE_STANDARD, values[ FADE_TIME ] );
		SetParamRange( FADE_TIME, 0.0f, 10.0f );
		SetParamInfo( CREDIT, "Built by WMGZ", FF_TYPE_EVENT, false );

		//nama asli tidak diubah supaya komposisi lama tetap terbaca
		SetParamDisplayName( SLOT, "Send To", false );
		SetParamDisplayName( AREA, "Area", false );
		SetParamDisplayName( HIDE, "Hide Original", false );
		SetParamDisplayName( FADE_TIME, "Transition (s)", false );
	}

	FFResult InitGL( const FFGLViewportStruct* vp ) override
	{
		if( !shader.Compile( vertexCode, fragmentCode ) || !quad.Initialise() )
		{
			DeInitGL();
			return FF_FAIL;
		}
		return CFFGLPlugin::InitGL( vp );
	}

	FFResult ProcessOpenGL( ProcessOpenGLStruct* pGL ) override
	{
		if( pGL->numInputTextures < 1 || pGL->inputTextures[ 0 ] == nullptr )
			return FF_FAIL;
		const FFGLTextureStruct& input = *pGL->inputTextures[ 0 ];
		GLint viewport[ 4 ];
		glGetIntegerv( GL_VIEWPORT, viewport );
		const float w = (float)viewport[ 2 ], h = (float)viewport[ 3 ];
		if( w < 1.0f || h < 1.0f )
			return FF_FAIL;

		const int area = std::min( std::max( (int)std::lround( values[ AREA ] ), 0 ), 2 );
		const float video = 16.0f / 9.0f, screen = w / h;
		const float areaW = area == AREA_CENTER ? std::min( video / screen, 1.0f ) : 1.0f;
		const float areaH = area == AREA_CENTER ? std::min( screen / video, 1.0f ) : 1.0f;
		LayerImage image;
		image.width = std::max( 1, (int)std::lround( w * areaW ) );
		image.height = std::max( 1, (int)std::lround( h * areaH ) );
		image.aspect = area == AREA_FULL ? screen : video;

		//clip yang tidak tampil tidak dirender, jadi jeda panjang = clip baru saja diklik
		const auto now = std::chrono::steady_clock::now();
		const bool started = firstFrame || now - lastFrame > std::chrono::milliseconds( 200 );
		firstFrame = false;
		lastFrame = now;
		InputHub& hub = InputHub::Get();
		const int slot = std::min( std::max( (int)std::lround( values[ SLOT ] ), 0 ), SLOTS - 1 );
		if( started )
		{
			fadeStart = now;
			old.aspect = 0.0f;//belum ada gambar lama
		}
		const float elapsed = std::chrono::duration< float >( now - fadeStart ).count();
		float fade = values[ FADE_TIME ] > 0.0f ? std::min( elapsed / values[ FADE_TIME ], 1.0f ) : 1.0f;

		const GLboolean blend = glIsEnabled( GL_BLEND ), scissor = glIsEnabled( GL_SCISSOR_TEST );
		glDisable( GL_BLEND );
		glDisable( GL_SCISSOR_TEST );
		{
			ScopedShaderBinding shaderBinding( shader.GetGLID() );
			ScopedSamplerActivation sampler( 0 );
			shader.Set( "InputTexture", 0 );
			shader.Set( "OldTexture", 1 );
			shader.Set( "Gain", 1.0f );
			shader.Set( "Fade", 1.0f );

			//Salin gambar clip lama selama masih dirender. Kalau sudah berhenti, salinan terakhirnya yang dipakai.
			LayerImage previous;
			if( fade < 1.0f && ( started || old.aspect > 0.0f ) && hub.GetPreviousLayer( this, slot, previous ) )
			{
				PrepareTarget( old, previous.width, previous.height );
				old.aspect = previous.aspect;
				Scoped2DTextureBinding binding( previous.texture );
				shader.Set( "MaxUV", 1.0f, 1.0f );
				shader.Set( "Area", 1.0f, 1.0f );
				glBindFramebuffer( GL_FRAMEBUFFER, old.fbo );
				glViewport( 0, 0, old.width, old.height );
				quad.Draw();
			}
			if( old.aspect <= 0.0f )
				fade = 1.0f;

			PrepareTarget( output, image.width, image.height );
			image.texture = output.texture;
			Scoped2DTextureBinding binding( input.Handle );
			ScopedSamplerActivation sampler1( 1 );
			Scoped2DTextureBinding oldBinding( fade < 1.0f ? old.texture : 0 );
			const FFGLTexCoords maxUV = GetMaxGLTexCoords( input );
			shader.Set( "MaxUV", maxUV.s, maxUV.t );
			shader.Set( "Area", areaW, areaH );
			shader.Set( "Fade", fade );
			if( fade < 1.0f )
				shader.Set( "OldArea", std::max( 1.0f, image.aspect / old.aspect ), std::max( 1.0f, old.aspect / image.aspect ) );
			glBindFramebuffer( GL_FRAMEBUFFER, output.fbo );
			glViewport( 0, 0, output.width, output.height );
			quad.Draw();

			glBindFramebuffer( GL_FRAMEBUFFER, pGL->HostFBO );
			glViewport( viewport[ 0 ], viewport[ 1 ], viewport[ 2 ], viewport[ 3 ] );
			shader.Set( "Area", 1.0f, 1.0f );
			shader.Set( "Fade", 1.0f );
			shader.Set( "Gain", values[ HIDE ] > 0.5f ? 0.0f : 1.0f );
			quad.Draw();
		}
		if( blend )
			glEnable( GL_BLEND );
		if( scissor )
			glEnable( GL_SCISSOR_TEST );
		hub.PutLayer( this, slot, image, started );
		return FF_SUCCESS;
	}

	FFResult DeInitGL() override
	{
		InputHub::Get().RemoveLayer( this );
		for( Target* target : { &output, &old } )
		{
			if( target->texture )
				glDeleteTextures( 1, &target->texture );
			if( target->fbo )
				glDeleteFramebuffers( 1, &target->fbo );
			*target = Target();
		}
		shader.FreeGLResources();
		quad.Release();
		return FF_SUCCESS;
	}

	FFResult SetFloatParameter( unsigned int index, float value ) override
	{
		if( index >= NUM_PARAMS )
			return FF_FAIL;
		values[ index ] = value;
		return FF_SUCCESS;
	}

	float GetFloatParameter( unsigned int index ) override
	{
		return index < NUM_PARAMS ? values[ index ] : 0.0f;
	}

private:
	struct Target
	{
		GLuint texture = 0, fbo = 0;
		int width = 0, height = 0;
		float aspect = 0.0f;
	};

	static void PrepareTarget( Target& target, int width, int height )
	{
		if( target.texture && target.width == width && target.height == height )
			return;
		target.width = width;
		target.height = height;
		if( !target.texture )
			glGenTextures( 1, &target.texture );
		glBindTexture( GL_TEXTURE_2D, target.texture );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
		glBindTexture( GL_TEXTURE_2D, 0 );
		if( !target.fbo )
			glGenFramebuffers( 1, &target.fbo );
		glBindFramebuffer( GL_FRAMEBUFFER, target.fbo );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.texture, 0 );
	}

	FFGLShader shader;
	FFGLScreenQuad quad;
	float values[ NUM_PARAMS ] = { 0.0f, 0.0f, 1.0f, 0.5f, 0.0f };
	Target output, old;
	std::chrono::steady_clock::time_point lastFrame, fadeStart;
	bool firstFrame = true;
};

static CFFGLPluginInfo PluginInfo(
	PluginFactory< LayerSender >,
	"CL03", "WMGZ_KirimLayer",
	2, 1, 1, 3,
	FF_EFFECT,
	"Sends this layer to a box in WMGZ_Layouter. Built by WMGZ",
	"WMGZ_Layouter" );
