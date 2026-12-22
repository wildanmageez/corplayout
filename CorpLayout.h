#pragma once
#include <FFGLSDK.h>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "Inputs.h"

class CorpLayout : public CFFGLPlugin
{
public:
	CorpLayout();
	~CorpLayout() override;

	FFResult InitGL( const FFGLViewportStruct* vp ) override;
	FFResult ProcessOpenGL( ProcessOpenGLStruct* pGL ) override;
	FFResult DeInitGL() override;
	FFResult SetFloatParameter( unsigned int index, float value ) override;
	float GetFloatParameter( unsigned int index ) override;
	FFResult SetTextParameter( unsigned int index, const char* value ) override;
	char* GetTextParameter( unsigned int index ) override;

private:
	//tekstur RGBA hasil konversi dari satu kamera atau NDI
	struct LiveTexture
	{
		GLuint planes[ 2 ] = {}, rgba = 0, fbo = 0;
		int width = 0, height = 0;
		uint64_t serial = 0;
		bool alpha = false;
	};
	struct Picture
	{
		GLuint texture = 0;
		float aspect = 1.0f;
		bool alpha = false;
	};

	void AddRange( unsigned int index, const std::string& name, float value, float min, float max, const char* group );
	void AddOption( unsigned int index, const std::string& name, const std::vector< std::string >& elements, float value, const char* group );
	void UpdateSourceNames( bool raiseEvent );
	float Get( int role, int setting ) const;
	int Option( unsigned int index, int count ) const;

	bool UpdateLive( LiveInput& input, LiveTexture& target, GLuint hostFbo );
	Picture GetPicture( int source, GLuint hostFbo );
	Picture GetFile( int role, GLuint hostFbo );
	void ReportPosition( int role );
	void ShowFileControls( int role, bool visible, bool raiseEvent );
	void ComputeLayout( float w, float h, float target[ 3 ][ 5 ] ) const;
	LayoutState Animate( float w, float h );

	ffglex::FFGLShader shader, convertShader;
	ffglex::FFGLScreenQuad quad;
	LiveTexture live[ NUM_KINDS ][ SLOTS ];
	//foto atau video untuk tiap kotak
	struct FileSlot
	{
		std::string path, text;//text = salinan untuk GetTextParameter
		std::shared_ptr< MediaFile > media;
		LiveTexture texture;
		//posisi yang baru dilaporkan ke Resolume, supaya tidak dikira geseran pengguna
		float reported[ 8 ] = {};
		unsigned int reports = 0;
		std::chrono::steady_clock::time_point lastReport, lastSeek;
	};
	//Resolume bisa mengganti parameter dari thread lain saat gambar sedang dirender
	std::mutex filesMutex;
	FileSlot files[ 3 ];
	std::unique_ptr< SpoutInput > spouts[ SLOTS ];
	std::vector< float > values;
	uint64_t namesVersion = 0;
	float box[ 3 ][ 5 ];//x, y, w, h, alpha untuk Cam A, Presentasi, Cam B
	std::chrono::steady_clock::time_point lastFrame, introStart;
	LayoutState previous = {};//layout clip sebelumnya, untuk transisi Lanjut
	bool firstFrame = true, replay = false, hasPrevious = false, triggered = false;
};
