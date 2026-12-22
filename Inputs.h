#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

//Satu frame mentah dari kamera atau NDI. Konversi warna dilakukan di GPU.
struct VideoFrame
{
	enum Format { NV12, YUY2, BGRA, UYVY } format = BGRA;
	int width = 0, height = 0;//bagian yang terlihat
	int rows = 0;             //tinggi buffer, bisa lebih besar dari height
	int stride = 0;           //byte per baris
	bool bottomUp = false, fullRange = false, bt601 = false;
	std::vector< uint8_t > data;
};

//Sumber yang dibaca di thread terpisah, jadi render tidak pernah menunggu perangkat.
class LiveInput
{
public:
	virtual ~LiveInput() = default;
	//Panggil tiap frame selama dipakai. keepOpen = tetap terbuka walaupun clip-nya tidak tampil.
	virtual void Use( bool keepOpen ) = 0;
	//frame terbaru, atau null kalau tidak ada sinyal
	virtual std::shared_ptr< const VideoFrame > Frame( uint64_t& serial ) = 0;
};

enum InputKind { INPUT_CAMERA, INPUT_SPOUT, INPUT_NDI, NUM_KINDS };
static const int SLOTS = 4;

struct LayoutState
{
	float box[ 3 ][ 5 ];
};

//Satu hub untuk seluruh Resolume. CorpLayout.dll dan CorpLayoutSource.dll memakai hub yang sama,
//supaya capture card tidak dibuka dua kali. Kalau isi class ini, LiveInput atau VideoFrame berubah,
//naikkan HUB_VERSION di Hub.cpp.
class InputHub
{
public:
	static InputHub& Get();
	virtual ~InputHub() = default;

	virtual void Touch() = 0;//jaga pencarian perangkat tetap berjalan
	virtual void WaitForNames() = 0;
	virtual uint64_t NamesVersion() = 0;
	virtual std::string Name( InputKind kind, int slot ) = 0;//kosong = slot belum terisi
	virtual bool NdiAvailable() = 0;
	virtual LiveInput& Live( InputKind kind, int slot ) = 0;//kamera atau NDI

	//posisi kotak yang terakhir tampil, untuk transisi antar clip
	virtual void PutLayout( const void* owner, const LayoutState& state ) = 0;
	virtual bool GetLayout( const void* owner, LayoutState& state ) = 0;
};

//Penerima Spout. Semua fungsi harus dipanggil dari thread render.
class SpoutInput
{
public:
	SpoutInput();
	~SpoutInput();

	bool Update( const std::string& sender, unsigned int hostFbo );//true kalau ada gambar
	void Release();
	unsigned int Texture() const { return texture; }
	int Width() const { return width; }
	int Height() const { return height; }

private:
	struct Impl;
	std::unique_ptr< Impl > impl;
	unsigned int texture = 0;
	int width = 0, height = 0;
	std::string name;
};
