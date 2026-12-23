#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct IDispatch;

//Satu halaman yang sudah digambar: BGRA, baris teratas lebih dulu.
struct SlideImage
{
	int page = 0, width = 0, height = 0;
	float aspect = 1.0f;//bentuk asli halaman
	std::vector< uint8_t > data;
};

enum SlideFit { FIT_INSIDE, FIT_FILL, FIT_STRETCH };

//PDF atau PowerPoint yang dibaca di thread terpisah. Tidak ada fungsi di sini yang menunggu file.
class SlideFile
{
public:
	enum State { OPENING, CONVERTING, READY, FAILED };

	//path = UTF-8. fresh = PPT dikonversi ulang walaupun hasil lamanya masih ada.
	static std::shared_ptr< SlideFile > Open( const std::string& path, bool fresh );
	virtual ~SlideFile() = default;
	virtual void Close() = 0;//wajib dipanggil sebelum objek dilepas

	virtual State Status() = 0;
	virtual double Seconds() = 0;//sejak mulai dibuka
	virtual std::string Error() = 0;
	virtual int Pages() = 0;

	//halaman yang harus siap, yang paling penting lebih dulu, untuk layar sebesar width x height
	virtual void Want( const std::vector< int >& pages, int width, int height, SlideFit fit ) = 0;
	virtual std::shared_ptr< const SlideImage > Image( int page ) = 0;//null = belum siap
};

bool PinModule();//DLL tidak boleh dilepas selama masih ada thread
std::wstring DataFolder();//tempat simpan plugin di komputer ini, kosong = gagal

//Mengubah PowerPoint jadi PDF. error kosong = berhasil.
std::string PowerPointToPdf( const std::wstring& source, const std::wstring& pdf );
//Bagian yang bicara dengan aplikasinya, dipisah supaya bisa dites tanpa PowerPoint.
//wasRunning = PowerPoint sudah dibuka orang, jadi jangan ditutup.
std::string ExportSlides( IDispatch* app, bool wasRunning, const std::wstring& source, const std::wstring& pdf );
