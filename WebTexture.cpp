#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include "WebTexture.h"

namespace
{
constexpr GLenum READ_ONLY = 0x0000;//WGL_ACCESS_READ_ONLY_NV

struct Wgl
{
	HANDLE( WINAPI* OpenDevice )( void* );
	BOOL( WINAPI* CloseDevice )( HANDLE );
	HANDLE( WINAPI* Register )( HANDLE, void*, GLuint, GLenum, GLenum );
	BOOL( WINAPI* Unregister )( HANDLE, HANDLE );
	BOOL( WINAPI* Lock )( HANDLE, GLint, HANDLE* );
	BOOL( WINAPI* Unlock )( HANDLE, GLint, HANDLE* );

	bool Load()
	{
		return Get( OpenDevice, "wglDXOpenDeviceNV" ) && Get( CloseDevice, "wglDXCloseDeviceNV" ) &&
			   Get( Register, "wglDXRegisterObjectNV" ) && Get( Unregister, "wglDXUnregisterObjectNV" ) &&
			   Get( Lock, "wglDXLockObjectsNV" ) && Get( Unlock, "wglDXUnlockObjectsNV" );
	}

private:
	template< class F >
	static bool Get( F& function, const char* name )
	{
		function = (F)(void*)wglGetProcAddress( name );
		return function != nullptr;
	}
} wgl;
}

void WebTexture::Update( WebPage& page )
{
	const WebFrame frame = page.BeginFrame();
	if( frame.serial && frame.serial != serial )
	{
		bool ok = false;
		if( !failed )
		{
			ok = CopyShared( frame );
			failed = !ok;
			if( failed )
			{
				CloseShared();
				page.UseMemory( true );
			}
			if( !reported )
				WebLog( ok ? "frames: shared on GPU" : "frames: copied through memory, GPU sharing unavailable" );
			reported = true;
		}
		else if( frame.image )
			ok = UploadImage( *frame.image );
		else
			page.UseMemory( true );//halaman dibuat ulang
		if( ok )
			serial = frame.serial;
	}
	page.EndFrame();
}

bool WebTexture::Prepare( int newWidth, int newHeight )
{
	if( id && width == newWidth && height == newHeight )
		return true;
	GLint bound, unpack, read, draw;
	glGetIntegerv( GL_TEXTURE_BINDING_2D, &bound );
	glGetIntegerv( GL_PIXEL_UNPACK_BUFFER_BINDING, &unpack );
	glGetIntegerv( GL_READ_FRAMEBUFFER_BINDING, &read );
	glGetIntegerv( GL_DRAW_FRAMEBUFFER_BINDING, &draw );
	glBindBuffer( GL_PIXEL_UNPACK_BUFFER, 0 );
	if( !id )
		glGenTextures( 1, &id );
	if( !fbo )
		glGenFramebuffers( 1, &fbo );
	glBindTexture( GL_TEXTURE_2D, id );
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, newWidth, newHeight, 0, GL_BGRA, GL_UNSIGNED_BYTE, nullptr );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glBindFramebuffer( GL_FRAMEBUFFER, fbo );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, id, 0 );
	const bool ok = glCheckFramebufferStatus( GL_FRAMEBUFFER ) == GL_FRAMEBUFFER_COMPLETE;
	glBindFramebuffer( GL_READ_FRAMEBUFFER, read );
	glBindFramebuffer( GL_DRAW_FRAMEBUFFER, draw );
	glBindTexture( GL_TEXTURE_2D, bound );
	glBindBuffer( GL_PIXEL_UNPACK_BUFFER, unpack );
	width = ok ? newWidth : 0;
	height = ok ? newHeight : 0;
	return ok;
}

bool WebTexture::CopyShared( const WebFrame& frame )
{
	if( !frame.device || !frame.texture )
		return false;
	if( device != frame.device )
	{
		CloseShared();
		if( !wgl.Load() || !( interop = wgl.OpenDevice( frame.device ) ) )
			return false;
		device = frame.device;
		device->AddRef();
	}
	Slot& slot = slots[ frame.slot ];
	if( slot.texture != frame.texture )
	{
		if( slot.object )
			wgl.Unregister( interop, slot.object );
		if( slot.texture )
			slot.texture->Release();
		if( slot.id )
			glDeleteTextures( 1, &slot.id );
		slot = Slot();
		glGenTextures( 1, &slot.id );
		slot.object = wgl.Register( interop, frame.texture, slot.id, GL_TEXTURE_2D, READ_ONLY );
		if( !slot.object )
			return false;
		slot.texture = frame.texture;
		slot.texture->AddRef();
	}
	if( !Prepare( frame.width, frame.height ) || !wgl.Lock( interop, 1, &slot.object ) )
		return false;
	GLint read, draw;
	glGetIntegerv( GL_READ_FRAMEBUFFER_BINDING, &read );
	glGetIntegerv( GL_DRAW_FRAMEBUFFER_BINDING, &draw );
	if( !sharedFbo )
		glGenFramebuffers( 1, &sharedFbo );
	glBindFramebuffer( GL_READ_FRAMEBUFFER, sharedFbo );
	glFramebufferTexture2D( GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, slot.id, 0 );
	const bool ok = glCheckFramebufferStatus( GL_READ_FRAMEBUFFER ) == GL_FRAMEBUFFER_COMPLETE;
	if( ok )
	{
		glBindFramebuffer( GL_DRAW_FRAMEBUFFER, fbo );
		glBlitFramebuffer( 0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST );
	}
	glFramebufferTexture2D( GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0 );
	glBindFramebuffer( GL_READ_FRAMEBUFFER, read );
	glBindFramebuffer( GL_DRAW_FRAMEBUFFER, draw );
	wgl.Unlock( interop, 1, &slot.object );
	return ok;
}

bool WebTexture::UploadImage( const WebImage& image )
{
	if( !Prepare( image.width, image.height ) )
		return false;
	GLint alignment, rowLength, skipRows, skipPixels, unpack, bound;
	glGetIntegerv( GL_UNPACK_ALIGNMENT, &alignment );
	glGetIntegerv( GL_UNPACK_ROW_LENGTH, &rowLength );
	glGetIntegerv( GL_UNPACK_SKIP_ROWS, &skipRows );
	glGetIntegerv( GL_UNPACK_SKIP_PIXELS, &skipPixels );
	glGetIntegerv( GL_PIXEL_UNPACK_BUFFER_BINDING, &unpack );
	glGetIntegerv( GL_TEXTURE_BINDING_2D, &bound );
	glBindBuffer( GL_PIXEL_UNPACK_BUFFER, 0 );
	glPixelStorei( GL_UNPACK_ALIGNMENT, 4 );
	glPixelStorei( GL_UNPACK_ROW_LENGTH, 0 );
	glPixelStorei( GL_UNPACK_SKIP_ROWS, 0 );
	glPixelStorei( GL_UNPACK_SKIP_PIXELS, 0 );
	glBindTexture( GL_TEXTURE_2D, id );
	glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, width, height, GL_BGRA, GL_UNSIGNED_BYTE, image.data.data() );
	glBindTexture( GL_TEXTURE_2D, bound );
	glPixelStorei( GL_UNPACK_ALIGNMENT, alignment );
	glPixelStorei( GL_UNPACK_ROW_LENGTH, rowLength );
	glPixelStorei( GL_UNPACK_SKIP_ROWS, skipRows );
	glPixelStorei( GL_UNPACK_SKIP_PIXELS, skipPixels );
	glBindBuffer( GL_PIXEL_UNPACK_BUFFER, unpack );
	return true;
}

void WebTexture::CloseShared()
{
	for( Slot& slot : slots )
	{
		if( slot.object )
			wgl.Unregister( interop, slot.object );
		if( slot.texture )
			slot.texture->Release();
		if( slot.id )
			glDeleteTextures( 1, &slot.id );
		slot = Slot();
	}
	if( interop )
		wgl.CloseDevice( interop );
	if( device )
		device->Release();
	interop = nullptr;
	device = nullptr;
}

void WebTexture::Release()
{
	CloseShared();
	if( sharedFbo )
		glDeleteFramebuffers( 1, &sharedFbo );
	if( fbo )
		glDeleteFramebuffers( 1, &fbo );
	if( id )
		glDeleteTextures( 1, &id );
	*this = WebTexture();
}
