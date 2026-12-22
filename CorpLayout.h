#pragma once
#include <FFGLSDK.h>
#include <chrono>
#include <memory>
#include <string>
#include <vector>
#include "Inputs.h"

class CorpLayout : public CFFGLPlugin
{
public:
	CorpLayout();

	FFResult InitGL( const FFGLViewportStruct* vp ) override;
	FFResult ProcessOpenGL( ProcessOpenGLStruct* pGL ) override;
	FFResult DeInitGL() override;
	FFResult SetFloatParameter( unsigned int index, float value ) override;
	float GetFloatParameter( unsigned int index ) override;

private:
	//tekstur RGBA hasil konversi dari satu kamera atau NDI
	struct LiveTexture
	{
		GLuint planes[ 2 ] = {}, rgba = 0, fbo = 0;
		int width = 0, height = 0;
		uint64_t serial = 0;
	};
	struct Picture
	{
		GLuint texture = 0;
		int width = 0, height = 0;
	};

	void AddRange( unsigned int index, const std::string& name, float value, float min, float max, const char* group );
	void AddOption( unsigned int index, const std::string& name, const std::vector< std::string >& elements, float value, const char* group );
	void UpdateSourceNames( bool raiseEvent );
	float Get( int role, int setting ) const;
	int Option( unsigned int index, int count ) const;

	bool UpdateLive( LiveInput& input, LiveTexture& target, GLuint hostFbo );
	Picture GetPicture( int source, GLuint hostFbo );
	void ComputeLayout( float w, float h, float target[ 3 ][ 5 ] ) const;
	LayoutState Animate( float w, float h );

	ffglex::FFGLShader shader, convertShader;
	ffglex::FFGLScreenQuad quad;
	LiveTexture live[ NUM_KINDS ][ SLOTS ];
	std::unique_ptr< SpoutInput > spouts[ SLOTS ];
	std::vector< float > values;
	uint64_t namesVersion = 0;
	float box[ 3 ][ 5 ];//x, y, w, h, alpha untuk Cam A, Presentasi, Cam B
	std::chrono::steady_clock::time_point lastFrame, introStart;
	LayoutState previous = {};//layout clip sebelumnya, untuk transisi Lanjut
	bool firstFrame = true, replay = false, hasPrevious = false;
};
