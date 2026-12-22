#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "SpoutReceiver.h"
#include "Inputs.h"
#include <algorithm>
#include <chrono>

struct SpoutInput::Impl
{
	SpoutReceiver receiver;
	std::chrono::steady_clock::time_point lastScan;
};

//Nomor slot tetap selama Resolume terbuka: pengirim baru selalu ditambahkan di belakang
static std::string SenderForSlot( SpoutReceiver& receiver, int slot )
{
	static std::mutex mutex;
	static std::vector< std::string > known;
	std::lock_guard< std::mutex > lock( mutex );
	for( int i = 0, count = receiver.GetSenderCount(); i < count; ++i )
	{
		char sender[ 256 ] = {};
		if( receiver.GetSender( i, sender, 256 ) && sender[ 0 ] &&
			std::find( known.begin(), known.end(), sender ) == known.end() )
			known.push_back( sender );
	}
	return slot < (int)known.size() ? known[ slot ] : "";
}

SpoutInput::SpoutInput( int slot ) :
	impl( new Impl ), slot( slot )
{
}

SpoutInput::~SpoutInput() = default;

bool SpoutInput::Update( unsigned int hostFbo )
{
	if( name.empty() )
	{
		const auto now = std::chrono::steady_clock::now();
		if( now - impl->lastScan < std::chrono::seconds( 1 ) )
			return false;
		impl->lastScan = now;
		name = SenderForSlot( impl->receiver, slot );
		if( name.empty() )
			return false;
		impl->receiver.SetReceiverName( name.c_str() );
	}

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
