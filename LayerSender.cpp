//Plugin "Corp Kirim Layer": mengirim gambar layer atau clip ini ke kotak di Corp Layout.
#include <FFGLSDK.h>
#include <algorithm>
#include <cmath>
#include "Inputs.h"
using namespace ffglex;

enum Param : FFUInt32 { SLOT, AREA, HIDE, NUM_PARAMS };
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
in vec2 uv;
out vec4 fragColor;
void main()
{
	fragColor = texture( InputTexture, ( ( uv - 0.5 ) * Area + 0.5 ) * MaxUV ) * Gain;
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
		SetParamElementInfo( AREA, 0, "16:9 di Tengah (clip Fit)", 0.0f );
		SetParamElementInfo( AREA, 1, "Seluruh Layar", 1.0f );
		SetParamElementInfo( AREA, 2, "16:9 yang Ditarik (clip Stretch)", 2.0f );
		SetParamInfo( HIDE, "Sembunyikan Layer Asli", FF_TYPE_BOOLEAN, true );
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

		const GLboolean blend = glIsEnabled( GL_BLEND ), scissor = glIsEnabled( GL_SCISSOR_TEST );
		glDisable( GL_BLEND );
		glDisable( GL_SCISSOR_TEST );
		if( !texture || image.width != width || image.height != height )
		{
			width = image.width;
			height = image.height;
			if( !texture )
				glGenTextures( 1, &texture );
			glBindTexture( GL_TEXTURE_2D, texture );
			glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
			glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
			glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
			glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
			glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
			glBindTexture( GL_TEXTURE_2D, 0 );
			if( !fbo )
				glGenFramebuffers( 1, &fbo );
			glBindFramebuffer( GL_FRAMEBUFFER, fbo );
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0 );
		}
		image.texture = texture;

		{
			ScopedShaderBinding shaderBinding( shader.GetGLID() );
			ScopedSamplerActivation sampler( 0 );
			Scoped2DTextureBinding binding( input.Handle );
			const FFGLTexCoords maxUV = GetMaxGLTexCoords( input );
			shader.Set( "InputTexture", 0 );
			shader.Set( "MaxUV", maxUV.s, maxUV.t );
			shader.Set( "Area", areaW, areaH );
			shader.Set( "Gain", 1.0f );
			glBindFramebuffer( GL_FRAMEBUFFER, fbo );
			glViewport( 0, 0, width, height );
			quad.Draw();

			glBindFramebuffer( GL_FRAMEBUFFER, pGL->HostFBO );
			glViewport( viewport[ 0 ], viewport[ 1 ], viewport[ 2 ], viewport[ 3 ] );
			shader.Set( "Area", 1.0f, 1.0f );
			shader.Set( "Gain", values[ HIDE ] > 0.5f ? 0.0f : 1.0f );
			quad.Draw();
		}
		if( blend )
			glEnable( GL_BLEND );
		if( scissor )
			glEnable( GL_SCISSOR_TEST );
		InputHub::Get().PutLayer( this, std::min( std::max( (int)std::lround( values[ SLOT ] ), 0 ), SLOTS - 1 ), image );
		return FF_SUCCESS;
	}

	FFResult DeInitGL() override
	{
		InputHub::Get().RemoveLayer( this );
		if( texture )
			glDeleteTextures( 1, &texture );
		if( fbo )
			glDeleteFramebuffers( 1, &fbo );
		texture = fbo = 0;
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
	FFGLShader shader;
	FFGLScreenQuad quad;
	float values[ NUM_PARAMS ] = { 0.0f, 0.0f, 1.0f };
	GLuint texture = 0, fbo = 0;
	int width = 0, height = 0;
};

static CFFGLPluginInfo PluginInfo(
	PluginFactory< LayerSender >,
	"CL03", "Corp Kirim Layer",
	2, 1, 1, 0,
	FF_EFFECT,
	"Kirim layer ini ke kotak di Corp Layout",
	"Corp Layout" );
