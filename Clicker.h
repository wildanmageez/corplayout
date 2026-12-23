#pragma once
#include <chrono>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

enum Click { CLICK_NEXT, CLICK_PREV, CLICK_BLACK };

//Membaca clicker presentasi, yang di Windows terlihat sebagai keyboard. Satu untuk seluruh Resolume.
//Tetap terbaca walaupun jendela Resolume sedang tidak aktif.
class Clicker
{
public:
	using Clock = std::chrono::steady_clock;
	enum State { ANY_KEYBOARD, WAITING, PAIRED };//ANY_KEYBOARD = belum ada clicker yang dipasangkan

	static Clicker& Get();
	void Start();//boleh dipanggil berkali-kali
	bool Failed();
	State Status();
	void Pair();//clicker yang dipencet berikutnya yang dipakai. Dipanggil lagi saat menunggu = lepas pasangan.
	//klik setelah serial, lalu serial maju ke yang terbaru
	std::vector< Click > Read( uint64_t& serial );

	//dipanggil thread pembaca; device kosong = bukan dari alat, misalnya remote desktop
	void Key( const std::wstring& device, unsigned int vk, bool down, Clock::time_point now );
	static std::wstring DeviceId( const std::wstring& path );

private:
	void Run();
	void Load();
	void Save( const std::wstring& id );

	std::mutex mutex;
	bool started = false, failed = false, waiting = false, dirty = false;
	Clock::time_point waitStart;
	std::wstring paired;
	std::map< std::pair< std::wstring, unsigned int >, Clock::time_point > held;
	std::deque< Click > clicks;//yang terakhir bernomor serial
	uint64_t serial = 0;
};
