#pragma once
//Alat bantu Media Foundation untuk Camera.cpp dan MediaFile.cpp
#include "Inputs.h"
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

static const DWORD VIDEO = (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM;

template< class T >
class Com
{
public:
	Com() = default;
	Com( const Com& ) = delete;
	Com& operator=( const Com& ) = delete;
	~Com() { Reset(); }
	void Reset()
	{
		if( p )
			p->Release();
		p = nullptr;
	}
	T** Put() { Reset(); return &p; }
	T* operator->() const { return p; }
	T* Get() const { return p; }
	explicit operator bool() const { return p != nullptr; }

private:
	T* p = nullptr;
};

//format aktif dari reader; false = format tidak didukung
bool ReadLayout( IMFSourceReader* reader, VideoFrame& out );
std::shared_ptr< VideoFrame > CopySample( IMFSample* sample, const VideoFrame& layout );
