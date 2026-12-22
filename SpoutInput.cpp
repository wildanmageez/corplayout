#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "SpoutReceiver.h"
#include "SpoutSenderNames.h"
#include "Worker.h"

struct SpoutInput::Impl
{
	SpoutReceiver receiver;
};

std::vector< FoundInput > ScanSpout()
{
	static spoutSenderNames& names = *new spoutSenderNames;
	std::vector< FoundInput > found;
	for( int i = 0, count = names.GetSenderCount(); i < count; ++i )
	{
		char sender[ 256 ] = {};
		if( names.GetSender( i, sender, 256 ) && sender[ 0 ] )
			found.push_back( { sender, sender } );
	}
	return found;
}

SpoutInput::SpoutInput() :
	impl( new Impl )
{
}

SpoutInput::~SpoutInput() = default;

bool SpoutInput::Update( const std::string& sender, unsigned int hostFbo )
{
	if( sender != name )
	{
		Release();
		name = sender;
		impl->receiver.SetReceiverName( name.c_str() );
	}
	if( name.empty() )
		return false;

	//true = dibalik, karena tekstur DirectX dimulai dari atas dan OpenGL dari bawah
	if( !impl->receiver.ReceiveTexture( texture, GL_TEXTURE_2D, true, hostFbo ) )
		return false;
	if( impl->receiver.IsUpdated() || texture == 0 )
	{
		width = (int)impl->receiver.GetSenderWidth();
		height = (int)impl->receiver.GetSenderHeight();
		if( width <= 0 || height <= 0 )
			return false;
		if( texture == 0 )
			glGenTextures( 1, &texture );
		GLint previous = 0;
		glGetIntegerv( GL_TEXTURE_BINDING_2D, &previous );
		glBindTexture( GL_TEXTURE_2D, texture );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F );//GL_CLAMP_TO_EDGE
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F );
		glBindTexture( GL_TEXTURE_2D, (GLuint)previous );
		return false;//gambar baru terisi di frame berikutnya
	}
	return true;
}

void SpoutInput::Release()
{
	impl->receiver.ReleaseReceiver();
	if( texture )
		glDeleteTextures( 1, &texture );
	texture = 0;
	name.clear();
}
