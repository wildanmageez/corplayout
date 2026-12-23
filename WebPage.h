#pragma once
//Satu halaman web yang hidup di thread sendiri. Dipakai WMGZWeb.cpp dan WebTexture.cpp.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct ID3D11Device;
struct ID3D11Texture2D;

struct WebImage
{
	int width = 0, height = 0;
	std::vector< uint8_t > data;//BGRA premultiplied, baris teratas dulu
};

struct WebFrame
{
	uint64_t serial = 0;//0 = belum ada gambar
	int slot = -1, width = 0, height = 0;
	//hanya berlaku sampai EndFrame
	ID3D11Device* device = nullptr;
	ID3D11Texture2D* texture = nullptr;
	std::shared_ptr< const WebImage > image;//hanya diisi kalau UseMemory( true )
};

struct WebCursor
{
	bool visible = false;
	float x = 0.0f, y = 0.0f;//piksel halaman, dari kiri atas
};

class WebPage
{
public:
	static constexpr int SLOTS = 3;
	enum State { IDLE, LOADING, READY, FAILED };

	static std::shared_ptr< WebPage > Create();
	virtual ~WebPage() = default;

	//semua fungsi di bawah langsung kembali, pekerjaannya di thread halaman
	virtual void Close() = 0;
	virtual void SetLink( const std::string& link ) = 0;
	virtual void Home() = 0;
	virtual void Reload() = 0;
	virtual void Back() = 0;
	virtual void Forward() = 0;
	virtual void ScrollTo( float position ) = 0;//0 = paling atas, 1 = paling bawah
	virtual void ScrollBy( float screens ) = 0;
	virtual void SetSize( int width, int height ) = 0;
	virtual void SetMuted( bool muted ) = 0;
	virtual void ShowControl() = 0;

	virtual void Touch() = 0;//dipanggil tiap frame selama clip tampil
	virtual State Status( std::string& error ) = 0;
	virtual WebCursor Cursor() = 0;

	virtual WebFrame BeginFrame() = 0;
	virtual void EndFrame() = 0;
	virtual void UseMemory( bool memory ) = 0;
};

void WebLog( const std::string& text );
