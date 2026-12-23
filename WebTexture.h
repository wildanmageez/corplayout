#pragma once
//Memindahkan gambar halaman ke tekstur OpenGL. Semua fungsi dipanggil dengan konteks GL aktif.
#include <FFGLSDK.h>
#include "WebPage.h"

class WebTexture
{
public:
	void Update( WebPage& page );
	void Release();
	GLuint id = 0;
	int width = 0, height = 0;

private:
	bool Prepare( int newWidth, int newHeight );
	bool CopyShared( const WebFrame& frame );
	bool UploadImage( const WebImage& image );
	void CloseShared();

	GLuint fbo = 0, sharedFbo = 0;
	uint64_t serial = 0;
	bool failed = false, reported = false;
	void* interop = nullptr;
	ID3D11Device* device = nullptr;
	struct Slot
	{
		ID3D11Texture2D* texture = nullptr;
		void* object = nullptr;
		GLuint id = 0;
	} slots[ WebPage::SLOTS ];
};
