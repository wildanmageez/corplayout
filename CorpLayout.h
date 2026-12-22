#pragma once
#include <FFGLSDK.h>
#include <chrono>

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
	ffglex::FFGLShader shader;
	ffglex::FFGLScreenQuad quad;
	float values[ 10 ];
	float box[ 3 ][ 5 ];//x, y, w, h, alpha untuk Cam A, Presentasi, Cam B
	std::chrono::steady_clock::time_point lastFrame;
	bool firstFrame = true;
};
