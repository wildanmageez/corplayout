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
	bool alpha = false;//BGRA premultiplied dengan transparansi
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

//Gambar yang dikirim plugin Kirim Layer. Teksturnya milik pengirim.
struct LayerImage
{
	unsigned int texture = 0;
	int width = 0, height = 0;
	float aspect = 1.0f;
};

//Satu hub untuk seluruh Resolume. Semua DLL Corp Layout memakai hub yang sama,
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

	//started = clip pengirim baru saja diklik; yang terakhir diklik yang tampil
	virtual void PutLayer( const void* owner, int slot, const LayerImage& image, bool started ) = 0;
	//gambar pengirim lain di slot yang sama, untuk transisi antar clip
	virtual bool GetPreviousLayer( const void* owner, int slot, LayerImage& image ) = 0;
	virtual void RemoveLayer( const void* owner ) = 0;//wajib sebelum teksturnya dihapus
	virtual bool GetLayer( int slot, LayerImage& image ) = 0;//false = layer tidak sedang tampil
};

//Foto atau video dari disk, dibaca di thread terpisah. Satu objek untuk satu kotak di satu clip.
class MediaFile : public LiveInput
{
public:
	static std::shared_ptr< MediaFile > Open( const std::string& path );//UTF-8
	virtual void Close() = 0;//wajib dipanggil sebelum objek dilepas

	virtual void Control( bool play, bool loop, float speed ) = 0;
	virtual void Seek( float position ) = 0;//0..1
	virtual bool Failed() = 0;
	virtual double Position() = 0;//detik
	virtual double Duration() = 0;//0 = foto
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
