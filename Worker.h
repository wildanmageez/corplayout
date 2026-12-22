#pragma once
//Dipakai di dalam Hub.cpp, Camera.cpp dan NdiInput.cpp saja
#include "Inputs.h"
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

using Clock = std::chrono::steady_clock;

struct FoundInput
{
	std::string id, name;
};

bool PinModule();//DLL tidak boleh dilepas selama masih ada thread
bool StartThread( std::function< void() > body );

//Thread pembaca satu perangkat. Objeknya tidak pernah dihapus, dan thread keluar sendiri kalau tidak dipakai.
class Worker : public LiveInput
{
public:
	explicit Worker( std::function< std::string() > id ) : id( std::move( id ) ) {}
	void Use( bool keepOpen ) override;
	std::shared_ptr< const VideoFrame > Frame( uint64_t& serial ) override;

protected:
	virtual void Run() = 0;
	bool Idle() const;//panggil dengan mutex terkunci
	void Publish( std::shared_ptr< const VideoFrame > newFrame );

	const std::function< std::string() > id;//perangkat untuk slot ini
	std::mutex mutex;
	std::condition_variable wake;
	bool running = false, keep = false;
	Clock::time_point lastUse, lastFrame;
	std::shared_ptr< const VideoFrame > frame;
	uint64_t serial = 0;
};

LiveInput* CreateCamera( std::function< std::string() > id );
std::vector< FoundInput > ScanCameras();//thread pemanggil harus sudah MFStartup
bool StartMedia();
void StopMedia( bool started );

LiveInput* CreateNdi( std::function< std::string() > id );
bool NdiLoad();
void* NdiFinderCreate();
void NdiFinderDestroy( void* finder );
std::vector< FoundInput > ScanNdi( void* finder );

std::vector< FoundInput > ScanSpout();
