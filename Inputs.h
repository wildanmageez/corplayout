#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

//Satu frame mentah dari kamera. Konversi warna dilakukan di GPU.
struct VideoFrame
{
	enum Format { NV12, YUY2, BGRA } format = BGRA;
	int width = 0, height = 0;//bagian yang terlihat
	int rows = 0;             //tinggi buffer, bisa lebih besar dari height
	int stride = 0;           //byte per baris
	bool bottomUp = false, fullRange = false, bt601 = false;
	std::vector< uint8_t > data;
};

//Kamera / capture card. Dibuka sekali untuk seluruh Resolume dan dibaca di thread terpisah,
//jadi render tidak pernah menunggu perangkat. Tertutup sendiri kalau 10 detik tidak dipakai.
class Camera
{
public:
	static const int COUNT = 4;
	static Camera& Get( int slot );

	void Use();//panggil tiap frame selama dipakai
	//frame terbaru, atau null kalau tidak ada sinyal
	std::shared_ptr< const VideoFrame > Frame( uint64_t& serial );
	std::string Name();

	struct Shared;

private:
	explicit Camera( int slot );
	void Run();

	const int slot;
	std::shared_ptr< Shared > shared;
};

//Penerima Spout. Semua fungsi harus dipanggil dari thread render.
class SpoutInput
{
public:
	static const int COUNT = 4;
	explicit SpoutInput( int slot );
	~SpoutInput();

	bool Update( unsigned int hostFbo );//true kalau ada gambar
	void Release();
	unsigned int Texture() const { return texture; }
	int Width() const { return width; }
	int Height() const { return height; }
	const std::string& Name() const { return name; }

private:
	struct Impl;
	std::unique_ptr< Impl > impl;
	const int slot;
	unsigned int texture = 0;
	int width = 0, height = 0;
	std::string name;
};
