#pragma once
#include <FFGLSDK.h>
#include <chrono>
#include <memory>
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
	//tekstur RGBA hasil konversi dari satu kamera
	struct CameraTexture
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

	bool UpdateCamera( int slot, GLuint hostFbo );
	Picture GetPicture( int source, GLuint hostFbo );

	ffglex::FFGLShader shader, convertShader;
	ffglex::FFGLScreenQuad quad;
	CameraTexture cameras[ Camera::COUNT ];
	std::unique_ptr< SpoutInput > spouts[ SpoutInput::COUNT ];
	float values[ 10 ];
	float box[ 3 ][ 5 ];//x, y, w, h, alpha untuk Cam A, Presentasi, Cam B
	std::chrono::steady_clock::time_point lastFrame;
	bool firstFrame = true;
};
