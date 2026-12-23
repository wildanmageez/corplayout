#include "CorpLayout.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
using namespace ffglex;

//Dibangun dua kali: WMGZ_LayouterFX.dll (efek) dan WMGZ_Layouter.dll (source, seukuran komposisi)
#ifdef CORP_SOURCE
static const bool IS_SOURCE = true;
#else
static const bool IS_SOURCE = false;
#endif

enum Param : FFUInt32
{
	PRESET, MARGIN, GAP, RADIUS, BORDER, SPEED, FRONT, KEEP_OPEN,
	INTRO, INTRO_TIME, INTRO_DELAY, INTRO_REPLAY,
	FIRST_ROLE
};
//pengaturan yang ada di tiap sumber
enum Setting
{
	SOURCE,
	FILE_PATH, FILE_TRANSPORT, FILE_LOOP, FILE_POSITION, FILE_SPEED, FILE_FROM_START,
	MODE, ZOOM, MOVE_X, MOVE_Y, MIRROR,
	BOX_SCALE, BOX_WIDTH, BOX_HEIGHT, BOX_X, BOX_Y,
	OPACITY, BRIGHTNESS, CONTRAST, SATURATION,
	NUM_SETTINGS
};
enum Transport { TRANSPORT_PLAY, TRANSPORT_PAUSE, TRANSPORT_STOP };
//Nomor parameter harus berurutan tanpa celah. CLIP_SIZE hanya ada di versi efek, jadi di source ditaruh paling akhir.
static const unsigned int LAST_ROLE = FIRST_ROLE + 3 * NUM_SETTINGS;
static const unsigned int CLIP_SIZE = IS_SOURCE ? LAST_ROLE + 1 : LAST_ROLE;
static const unsigned int CREDIT = IS_SOURCE ? LAST_ROLE : LAST_ROLE + 1;
static const unsigned int NUM_PARAMS = LAST_ROLE + 2;
static unsigned int RoleParam( int role, int setting ) { return FIRST_ROLE + role * NUM_SETTINGS + setting; }

enum Intro { INTRO_NONE, INTRO_FADE, INTRO_SIDES, INTRO_BOTTOM, INTRO_ZOOM, INTRO_CONTINUE, NUM_INTROS };

//nilai pilihan sumber; jangan diubah urutannya karena tersimpan di komposisi
enum Source { SOURCE_NONE, SOURCE_CLIP, SOURCE_CAMERA, SOURCE_SPOUT = SOURCE_CAMERA + SLOTS, SOURCE_NDI = SOURCE_SPOUT + SLOTS, SOURCE_LAYER = SOURCE_NDI + SLOTS, SOURCE_FILE = SOURCE_LAYER + SLOTS, NUM_SOURCES };
//untuk sumber dari hub: kamera, Spout dan NDI
static InputKind KindOf( int source ) { return source >= SOURCE_NDI ? INPUT_NDI : source >= SOURCE_SPOUT ? INPUT_SPOUT : INPUT_CAMERA; }
static int SlotOf( int source ) { return ( source - SOURCE_CAMERA ) % SLOTS; }

//roleNames dipakai di nama asli parameter, yang tidak boleh berubah supaya komposisi lama tetap terbaca
static const char* const roleNames[] = { "Cam A", "Presentasi", "Cam B" };
static const char* const roleLabels[] = { "Cam A", "Presentation", "Cam B" };

static CFFGLPluginInfo PluginInfo(
	PluginFactory< CorpLayout >,
	IS_SOURCE ? "CL02" : "CL01", IS_SOURCE ? "WMGZ_Layouter" : "WMGZ_LayouterFX",
	2, 1, 1, 8,
	IS_SOURCE ? FF_SOURCE : FF_EFFECT,
	"Live camera and presentation layouts for events. Built by WMGZ",
	"WMGZ_Layouter" );

static const char vertexCode[] = R"(#version 410 core
layout( location = 0 ) in vec4 vPosition;
layout( location = 1 ) in vec2 vUV;
out vec2 uv;
void main()
{
	gl_Position = vPosition;
	uv = vUV;
}
)";

//frame kamera atau NDI -> RGB
static const char convertCode[] = R"(#version 410 core
uniform sampler2D Plane0, Plane1;
uniform vec2 Visible;//ukuran gambar dalam piksel
uniform int Format, BottomUp, FullRange, BT601, HasAlpha;
in vec2 uv;
out vec4 fragColor;
void main()
{
	vec2 pixel = vec2( uv.x, BottomUp == 1 ? uv.y : 1.0 - uv.y ) * Visible;
	ivec2 at = ivec2( pixel );
	if( Format == 2 )
	{
		vec4 color = texelFetch( Plane0, at, 0 );
		fragColor = vec4( color.rgb, HasAlpha == 1 ? color.a : 1.0 );
		return;
	}
	vec3 yuv;
	vec2 luma = texelFetch( Plane0, at, 0 ).rg;
	yuv.x = Format == 3 ? luma.g : luma.r;
	if( Format == 0 )
		yuv.yz = texture( Plane1, pixel * 0.5 / vec2( textureSize( Plane1, 0 ) ) ).rg;
	else
	{
		vec4 pair4 = texture( Plane1, pixel * vec2( 0.5, 1.0 ) / vec2( textureSize( Plane1, 0 ) ) );
		yuv.yz = Format == 3 ? pair4.rb : pair4.ga;
	}
	yuv -= vec3( FullRange == 1 ? 0.0 : 16.0 / 255.0, 128.0 / 255.0, 128.0 / 255.0 );
	if( FullRange == 0 )
		yuv *= vec3( 255.0 / 219.0, 255.0 / 224.0, 255.0 / 224.0 );
	vec4 k = BT601 == 1 ? vec4( 1.402, 0.344136, 0.714136, 1.772 ) : vec4( 1.5748, 0.187324, 0.468124, 1.8556 );
	fragColor = vec4( clamp( vec3( yuv.x + k.x * yuv.z, yuv.x - k.y * yuv.y - k.z * yuv.z, yuv.x + k.w * yuv.y ), 0.0, 1.0 ), 1.0 );
}
)";

static const char fragmentCode[] = R"(#version 410 core
uniform sampler2D InputTexture, TexA, TexP, TexB;
uniform vec2 MaxUV;
uniform vec2 Size;
uniform vec4 BoxA, BoxP, BoxB;
uniform vec3 Alpha;
uniform float Radius, Border;
uniform int HasClip;
uniform ivec3 Kind;//0 warna, 1 clip, 2 gambar, 3 tidak ada sinyal, 4 gambar dengan transparansi
uniform vec3 Aspect;
uniform vec2 ClipSize;//bagian clip yang berisi gambar
uniform ivec3 Mode;//0 penuh, 1 utuh, 2 tarik
uniform vec4 View[ 3 ];//zoom, geser x, geser y, cermin
uniform vec3 Color[ 3 ];//brightness, contrast, saturation
uniform int Front;
in vec2 uv;
out vec4 fragColor;

vec4 drawBox( vec4 base, vec4 box, int role, sampler2D tex, vec3 placeholder )
{
	float alpha = Alpha[ role ];
	if( alpha <= 0.001 )
		return base;
	vec2 halfSize = box.zw * Size * 0.5;
	vec2 p = uv * Size - ( box.xy * Size + halfSize );
	float r = min( Radius * Size.y, min( halfSize.x, halfSize.y ) );
	vec2 q = abs( p ) - halfSize + r;
	float d = length( max( q, 0.0 ) ) + min( max( q.x, q.y ), 0.0 ) - r;

	int kind = Kind[ role ];
	vec4 content = vec4( kind == 3 ? vec3( 0.06 ) : placeholder, 1.0 );
	if( kind == 1 || kind == 2 || kind == 4 )
	{
		vec4 view = View[ role ];
		float ratio = halfSize.x / halfSize.y / Aspect[ role ];
		vec2 local = ( p / ( halfSize * 2.0 ) - view.yz ) / view.x;
		local.x *= view.w;
		//penuh = dipotong supaya kotak terisi, utuh = diperkecil supaya tidak ada yang terpotong
		if( Mode[ role ] < 2 )
		{
			if( ( ratio < 1.0 ) != ( Mode[ role ] == 1 ) )
				local.x *= ratio;
			else
				local.y /= ratio;
		}
		if( kind == 1 )
		{
			vec2 limit = ClipSize * 0.5 - 1.0 / Size;
			content = texture( InputTexture, ( clamp( local * ClipSize, -limit, limit ) + 0.5 ) * MaxUV );
		}
		else
		{
			content = texture( tex, local + 0.5 );
			if( kind == 2 )
				content.a = 1.0;
		}
		//toleransi satu piksel supaya sumber 16:9 tidak bergaris hitam di tepi
		if( any( greaterThan( abs( local ) - 0.5, 1.0 / ( halfSize * 2.0 ) ) ) )
			content = vec4( 0.0, 0.0, 0.0, kind == 4 ? 0.0 : 1.0 );
		else if( content.a > 0.0 )
		{
			vec3 rgb = content.rgb / content.a;
			rgb = mix( vec3( dot( rgb, vec3( 0.2126, 0.7152, 0.0722 ) ) ), rgb, Color[ role ].z );
			rgb = ( rgb - 0.5 ) * Color[ role ].y + 0.5 + Color[ role ].x;
			content.rgb = clamp( rgb, 0.0, 1.0 ) * content.a;
		}
	}
	float edge = smoothstep( -1.0, 0.0, d + Border * Size.y );
	if( Border > 0.0 )
		content = mix( content, vec4( 1.0 ), edge );

	float mask = ( 1.0 - smoothstep( -0.5, 0.5, d ) ) * alpha;
	return mix( base, content, mask );
}

vec4 drawRole( vec4 base, int role )
{
	if( role == 0 )
		return drawBox( base, BoxA, 0, TexA, vec3( 0.15, 0.35, 0.7 ) );
	if( role == 1 )
		return drawBox( base, BoxP, 1, TexP, vec3( 0.7, 0.15, 0.15 ) );
	return drawBox( base, BoxB, 2, TexB, vec3( 0.15, 0.55, 0.3 ) );
}

void main()
{
	//latar = clip; versi source transparan supaya layer bawah terlihat
	vec4 color = HasClip == 1 ? texture( InputTexture, uv * MaxUV ) : vec4( 0.0 );
	for( int role = 0; role < 3; ++role )
		if( role != Front )
			color = drawRole( color, role );
	color = drawRole( color, Front );
	fragColor = color;
}
)";

CorpLayout::CorpLayout() :
	values( NUM_PARAMS, 0.0f ),
	box{}
{
	SetMinInputs( IS_SOURCE ? 0 : 1 );
	SetMaxInputs( IS_SOURCE ? 0 : 1 );

	AddOption( PRESET, "Preset", { "A + Presentation + B", "A + Presentation", "Presentation + B", "A + B", "Full Presentation", "Full Cam A", "Full Cam B" }, 0.0f, "Layout" );
	AddRange( MARGIN, "Margin", 0.3f, 0.0f, 1.0f, "Layout" );
	AddRange( GAP, "Gap", 0.2f, 0.0f, 1.0f, "Layout" );
	AddRange( RADIUS, "Corner Radius", 0.2f, 0.0f, 1.0f, "Layout" );
	AddRange( BORDER, "Border", 0.15f, 0.0f, 1.0f, "Layout" );
	AddRange( SPEED, "Transition Speed", 0.5f, 0.0f, 1.0f, "Layout" );
	AddOption( FRONT, "Kotak Paling Depan", { roleLabels[ 0 ], roleLabels[ 1 ], roleLabels[ 2 ] }, 1.0f, "Layout" );
	SetParamInfo( KEEP_OPEN, "Kamera Selalu Siap", FF_TYPE_BOOLEAN, true );
	SetParamGroup( KEEP_OPEN, "Layout" );
	values[ KEEP_OPEN ] = 1.0f;

	AddOption( INTRO, "Transisi Masuk", { "None", "Fade", "Slide from Sides", "Slide from Bottom", "Zoom", "Continue from Previous Layout" }, INTRO_FADE, "Intro Transition" );
	AddRange( INTRO_TIME, "Durasi Transisi (detik)", 0.8f, 0.1f, 5.0f, "Intro Transition" );
	AddRange( INTRO_DELAY, "Jeda Antar Kotak (detik)", 0.1f, 0.0f, 1.0f, "Intro Transition" );
	SetParamInfo( INTRO_REPLAY, "Putar Ulang Transisi", FF_TYPE_EVENT, false );
	SetParamGroup( INTRO_REPLAY, "Intro Transition" );

	for( int role = 0; role < 3; ++role )
	{
		const char* const group = roleLabels[ role ];
		//Resolume memotong nama parameter jadi 16 huruf. Nama yang jadi kembar setelah dipotong bisa membuat
		//Resolume crash saat dibuka, jadi 16 huruf pertama tiap nama harus unik.
		const std::string prefix = std::string( roleNames[ role ] ) + " ";
		const std::string suffix = role == 1 ? " Pres" : " " + prefix.substr( 0, 5 );
		auto range = [ & ]( int setting, const std::string& name, float value, float min, float max ) {
			AddRange( RoleParam( role, setting ), name, value, min, max, group );
		};
		AddOption( RoleParam( role, SOURCE ), std::string( "Sumber " ) + roleNames[ role ], std::vector< std::string >( IS_SOURCE ? NUM_SOURCES - 1 : NUM_SOURCES ), 0.0f, group );
		SetFileParamInfo( RoleParam( role, FILE_PATH ), ( prefix + "File" ).c_str(),
						  { "jpg", "jpeg", "png", "bmp", "tif", "tiff", "gif", "webp", "heic", "mp4", "mov", "m4v", "wmv", "avi", "mkv" }, "" );
		SetParamGroup( RoleParam( role, FILE_PATH ), group );
		auto toggle = [ & ]( int setting, const std::string& name, unsigned int type, bool value ) {
			SetParamInfo( RoleParam( role, setting ), name.c_str(), type, value );
			SetParamGroup( RoleParam( role, setting ), group );
			values[ RoleParam( role, setting ) ] = value ? 1.0f : 0.0f;
		};
		AddOption( RoleParam( role, FILE_TRANSPORT ), "Player" + suffix, { "Play", "Pause", "Stop" }, 0.0f, group );
		AddOption( RoleParam( role, FILE_LOOP ), "Ulang" + suffix, { "Loop", "Once" }, 0.0f, group );
		range( FILE_POSITION, "Posisi" + suffix, 0.0f, 0.0f, 1.0f );
		range( FILE_SPEED, "Speed" + suffix, 1.0f, 0.25f, 2.0f );
		toggle( FILE_FROM_START, "Restart" + suffix, FF_TYPE_BOOLEAN, true );
		ShowFileControls( role, false, false );
		//kamera dipotong supaya penuh, slide presentasi jangan sampai terpotong
		AddOption( RoleParam( role, MODE ), prefix + "Mode Gambar", { "Fill (cropped)", "Fit", "Stretch" }, role == 1 ? 1.0f : 0.0f, group );
		range( ZOOM, prefix + "Zoom Gambar", 1.0f, 0.2f, 3.0f );
		range( MOVE_X, "Geser X" + suffix, 0.0f, -1.0f, 1.0f );
		range( MOVE_Y, "Geser Y" + suffix, 0.0f, -1.0f, 1.0f );
		toggle( MIRROR, prefix + "Cermin", FF_TYPE_BOOLEAN, false );
		range( BOX_SCALE, prefix + "Scale Kotak", 1.0f, 0.2f, 3.0f );
		range( BOX_WIDTH, prefix + "Lebar Kotak", 1.0f, 0.2f, 3.0f );
		range( BOX_HEIGHT, prefix + "Tinggi Kotak", 1.0f, 0.2f, 3.0f );
		range( BOX_X, "Kotak X" + suffix, 0.0f, -1.0f, 1.0f );
		range( BOX_Y, "Kotak Y" + suffix, 0.0f, -1.0f, 1.0f );
		range( OPACITY, prefix + "Opacity", 1.0f, 0.0f, 1.0f );
		range( BRIGHTNESS, prefix + "Brightness", 0.0f, -1.0f, 1.0f );
		range( CONTRAST, prefix + "Contrast", 1.0f, 0.0f, 2.0f );
		range( SATURATION, prefix + "Saturation", 1.0f, 0.0f, 2.0f );
	}
	//Nama asli harus unik karena dipakai untuk menyimpan komposisi. Yang tampil cukup yang pendek.
	//Tanpa event, karena SDK meminta event tidak dikirim saat plugin baru dibuat.
	static const char* const labels[ NUM_SETTINGS ] = {
		"Source", "File", "Player", "Repeat", "Position", "Speed", "Auto Restart",
		"Mode", "Zoom", "Move X", "Move Y", "Mirror",
		"Box Scale", "Box Width", "Box Height", "Box X", "Box Y",
		"Opacity", "Brightness", "Contrast", "Saturation" };
	for( int role = 0; role < 3; ++role )
		for( int setting = 0; setting < NUM_SETTINGS; ++setting )
			SetParamDisplayName( RoleParam( role, setting ), labels[ setting ], false );
	SetParamDisplayName( SPEED, "Layout Speed", false );
	SetParamDisplayName( FRONT, "Front Box", false );
	SetParamDisplayName( KEEP_OPEN, "Keep Cams Ready", false );
	SetParamDisplayName( INTRO, "Type", false );
	SetParamDisplayName( INTRO_TIME, "Duration (s)", false );
	SetParamDisplayName( INTRO_DELAY, "Delay (s)", false );
	SetParamDisplayName( INTRO_REPLAY, "Test", false );

	//harus sama dengan Auto Size di Resolume; video dianggap 16:9
	if( !IS_SOURCE )
		AddOption( CLIP_SIZE, "Auto Size Clip", { "Fit", "Stretch" }, 0.0f, "Clip" );
	SetParamInfo( CREDIT, "Built by WMGZ", FF_TYPE_EVENT, false );
	SetParamGroup( CREDIT, "Info" );

	InputHub::Get().Touch();
	InputHub::Get().WaitForNames();
	UpdateSourceNames( false );
}

CorpLayout::~CorpLayout()
{
	for( FileSlot& file : files )
		if( file.media )
			file.media->Close();
}

//tombol video hanya tampil kalau sumbernya File
void CorpLayout::ShowFileControls( int role, bool visible, bool raiseEvent )
{
	for( int setting = FILE_PATH; setting <= FILE_FROM_START; ++setting )
		SetParamVisibility( RoleParam( role, setting ), visible, raiseEvent );
}

void CorpLayout::AddRange( unsigned int index, const std::string& name, float value, float min, float max, const char* group )
{
	SetParamInfo( index, name.c_str(), FF_TYPE_STANDARD, value );
	//SetParamInfo membatasi nilai awal ke 0..1
	if( ParamInfo* info = FindParamInfo( index ) )
		info->defaultFloatVal = value;
	SetParamRange( index, min, max );
	SetParamGroup( index, group );
	values[ index ] = value;
}

void CorpLayout::AddOption( unsigned int index, const std::string& name, const std::vector< std::string >& elements, float value, const char* group )
{
	SetOptionParamInfo( index, name.c_str(), (unsigned int)elements.size(), value );
	for( unsigned int i = 0; i < elements.size(); ++i )
		SetParamElementInfo( index, i, elements[ i ].c_str(), (float)i );
	SetParamGroup( index, group );
	values[ index ] = value;
}

//isi dropdown sumber dengan nama perangkat yang ditemukan
void CorpLayout::UpdateSourceNames( bool raiseEvent )
{
	InputHub& hub = InputHub::Get();
	const uint64_t version = hub.NamesVersion();
	if( version == namesVersion )
		return;
	namesVersion = version;

	static const char* const kinds[] = { "Camera", "Spout", "NDI" };
	std::vector< std::string > names;
	std::vector< float > elementValues;
	for( int source = 0; source < NUM_SOURCES; ++source )
	{
		if( IS_SOURCE && source == SOURCE_CLIP )
			continue;
		if( source < SOURCE_CAMERA )
			names.push_back( source == SOURCE_NONE ? "Empty (color)" : "This Clip" );
		else if( source == SOURCE_FILE )
			names.push_back( "Photo/Video File" );
		else if( source >= SOURCE_LAYER )
			names.push_back( "Layer " + std::to_string( source - SOURCE_LAYER + 1 ) + " (WMGZ_KirimLayer)" );
		else
		{
			const std::string slot = std::string( kinds[ KindOf( source ) ] ) + " " + std::to_string( SlotOf( source ) + 1 );
			const std::string device = hub.Name( KindOf( source ), SlotOf( source ) );
			names.push_back( device.empty() ? slot + " (empty)" : device + " [" + slot + "]" );
		}
		elementValues.push_back( (float)source );
	}
	for( int role = 0; role < 3; ++role )
		SetParamElements( RoleParam( role, SOURCE ), names, elementValues, raiseEvent );
}

float CorpLayout::Get( int role, int setting ) const
{
	return values[ RoleParam( role, setting ) ];
}

int CorpLayout::Option( unsigned int index, int count ) const
{
	return std::min( std::max( (int)std::lround( values[ index ] ), 0 ), count - 1 );
}

FFResult CorpLayout::InitGL( const FFGLViewportStruct* vp )
{
	if( !shader.Compile( vertexCode, fragmentCode ) || !convertShader.Compile( vertexCode, convertCode ) || !quad.Initialise() )
	{
		DeInitGL();
		return FF_FAIL;
	}
	firstFrame = true;
	return CFFGLPlugin::InitGL( vp );
}

static void SetupTexture( GLuint& texture )
{
	if( texture == 0 )
		glGenTextures( 1, &texture );
	glBindTexture( GL_TEXTURE_2D, texture );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
}

//Unggah frame terbaru dan ubah ke RGB. false = tidak ada sinyal.
bool CorpLayout::UpdateLive( LiveInput& input, LiveTexture& target, GLuint hostFbo )
{
	uint64_t serial = 0;
	const std::shared_ptr< const VideoFrame > frame = input.Frame( serial );
	if( !frame )
		return false;
	if( target.rgba && target.serial == serial )
		return true;
	target.serial = serial;
	target.alpha = frame->alpha;

	//simpan state milik Resolume
	GLint viewport[ 4 ], alignment, rowLength, unpackBuffer;
	glGetIntegerv( GL_VIEWPORT, viewport );
	glGetIntegerv( GL_UNPACK_ALIGNMENT, &alignment );
	glGetIntegerv( GL_UNPACK_ROW_LENGTH, &rowLength );
	glGetIntegerv( GL_PIXEL_UNPACK_BUFFER_BINDING, &unpackBuffer );
	const GLboolean blend = glIsEnabled( GL_BLEND ), scissor = glIsEnabled( GL_SCISSOR_TEST );
	glDisable( GL_BLEND );
	glDisable( GL_SCISSOR_TEST );
	glBindBuffer( GL_PIXEL_UNPACK_BUFFER, 0 );
	glPixelStorei( GL_UNPACK_ALIGNMENT, 1 );

	ScopedSamplerActivation sampler0( 0 );
	const uint8_t* data = frame->data.data();
	const int w = frame->width, h = frame->height, stride = frame->stride;
	const int skip = frame->bottomUp ? ( frame->rows - h ) * stride : 0;
	auto upload = [ & ]( GLuint& texture, GLint internal, int tw, int th, GLenum format, int bytes, const uint8_t* source ) {
		SetupTexture( texture );
		glPixelStorei( GL_UNPACK_ROW_LENGTH, stride / bytes );
		glTexImage2D( GL_TEXTURE_2D, 0, internal, tw, th, 0, format, GL_UNSIGNED_BYTE, source );
	};
	switch( frame->format )
	{
	case VideoFrame::NV12:
		upload( target.planes[ 0 ], GL_R8, w, h, GL_RED, 1, data );
		upload( target.planes[ 1 ], GL_RG8, ( w + 1 ) / 2, ( h + 1 ) / 2, GL_RG, 2, data + (size_t)stride * frame->rows );
		break;
	case VideoFrame::YUY2:
	case VideoFrame::UYVY:
		upload( target.planes[ 0 ], GL_RG8, w, h, GL_RG, 2, data );
		upload( target.planes[ 1 ], GL_RGBA8, ( w + 1 ) / 2, h, GL_RGBA, 4, data );
		break;
	default:
		upload( target.planes[ 0 ], GL_RGBA8, w, h, GL_BGRA, 4, data + skip );
	}
	if( target.width != w || target.height != h || !target.fbo )
	{
		target.width = w;
		target.height = h;
		SetupTexture( target.rgba );
		glPixelStorei( GL_UNPACK_ROW_LENGTH, 0 );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
		if( !target.fbo )
			glGenFramebuffers( 1, &target.fbo );
		glBindFramebuffer( GL_FRAMEBUFFER, target.fbo );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.rgba, 0 );
	}
	glBindTexture( GL_TEXTURE_2D, 0 );
	glBindFramebuffer( GL_FRAMEBUFFER, target.fbo );
	glViewport( 0, 0, w, h );
	{
		ScopedShaderBinding binding( convertShader.GetGLID() );
		Scoped2DTextureBinding plane0( target.planes[ 0 ] );
		ScopedSamplerActivation sampler1( 1 );
		Scoped2DTextureBinding plane1( target.planes[ 1 ] );
		convertShader.Set( "Plane0", 0 );
		convertShader.Set( "Plane1", 1 );
		convertShader.Set( "Visible", (float)w, (float)h );
		convertShader.Set( "Format", (int)frame->format );
		convertShader.Set( "BottomUp", frame->bottomUp ? 1 : 0 );
		convertShader.Set( "FullRange", frame->fullRange ? 1 : 0 );
		convertShader.Set( "BT601", frame->bt601 ? 1 : 0 );
		convertShader.Set( "HasAlpha", frame->alpha ? 1 : 0 );
		quad.Draw();
	}

	glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
	glViewport( viewport[ 0 ], viewport[ 1 ], viewport[ 2 ], viewport[ 3 ] );
	glPixelStorei( GL_UNPACK_ALIGNMENT, alignment );
	glPixelStorei( GL_UNPACK_ROW_LENGTH, rowLength );
	glBindBuffer( GL_PIXEL_UNPACK_BUFFER, unpackBuffer );
	if( blend )
		glEnable( GL_BLEND );
	if( scissor )
		glEnable( GL_SCISSOR_TEST );
	return true;
}

CorpLayout::Picture CorpLayout::GetPicture( int source, GLuint hostFbo )
{
	InputHub& hub = InputHub::Get();
	Picture picture;
	if( source >= SOURCE_LAYER )
	{
		LayerImage image;
		if( hub.GetLayer( source - SOURCE_LAYER, image ) )
			picture = { image.texture, image.aspect, true };
		return picture;
	}
	const InputKind kind = KindOf( source );
	const int slot = SlotOf( source );
	if( kind == INPUT_SPOUT )
	{
		std::unique_ptr< SpoutInput >& spout = spouts[ slot ];
		if( !spout )
			spout.reset( new SpoutInput );
		if( spout->Update( hub.Name( kind, slot ), hostFbo ) )
			picture = { spout->Texture(), (float)spout->Width() / spout->Height(), false };
		return picture;
	}
	LiveInput& input = hub.Live( kind, slot );
	LiveTexture& target = live[ kind ][ slot ];
	input.Use( values[ KEEP_OPEN ] > 0.5f );
	if( UpdateLive( input, target, hostFbo ) )
		picture = { target.rgba, (float)target.width / target.height, target.alpha };
	return picture;
}

CorpLayout::Picture CorpLayout::GetFile( int role, GLuint hostFbo )
{
	Picture picture;
	FileSlot& file = files[ role ];
	if( file.path.empty() )
		return picture;
	if( !file.media )
	{
		file.media = MediaFile::Open( file.path );
		file.texture.serial = 0;
	}
	else if( triggered && Get( role, FILE_FROM_START ) > 0.5f )
		file.media->Seek( 0.0f );
	file.media->Control( Option( RoleParam( role, FILE_TRANSPORT ), 3 ) == TRANSPORT_PLAY, Option( RoleParam( role, FILE_LOOP ), 2 ) == 0, Get( role, FILE_SPEED ) );
	if( UpdateLive( *file.media, file.texture, hostFbo ) )
		picture = { file.texture.rgba, (float)file.texture.width / file.texture.height, file.texture.alpha };
	return picture;
}

//Slider posisi ikut berjalan bersama video
void CorpLayout::ReportPosition( int role )
{
	FileSlot& file = files[ role ];
	const double duration = file.media ? file.media->Duration() : 0.0;
	const auto now = std::chrono::steady_clock::now();
	if( duration <= 0.0 || now - file.lastReport < std::chrono::milliseconds( 200 ) || now - file.lastSeek < std::chrono::milliseconds( 500 ) )
		return;
	const unsigned int index = RoleParam( role, FILE_POSITION );
	const float position = std::min( std::max( (float)( file.media->Position() / duration ), 0.0f ), 1.0f );
	if( position == values[ index ] )
		return;
	file.lastReport = now;
	file.reported[ file.reports++ % 8 ] = position;
	values[ index ] = position;
	RaiseParamEvent( index, FF_EVENT_FLAG_VALUE );
}

static std::string TimeText( double seconds )
{
	const int total = (int)seconds;
	char text[ 32 ];
	snprintf( text, sizeof( text ), "%02d:%02d", total / 60, total % 60 );
	return text;
}

//Posisi tujuan tiap kotak dalam skala 0..1; alpha 0 = tidak ada di preset ini
void CorpLayout::ComputeLayout( float w, float h, float target[ 3 ][ 5 ] ) const
{
	const float my = values[ MARGIN ] * 0.1f, mx = my * h / w;
	const float gap = values[ GAP ] * 0.1f * h / w;
	const float fullW = 1.0f - 2.0f * mx, fullH = 1.0f - 2.0f * my;
	auto place = [ & ]( int i, float x, float bw, float bh ) {
		const float t[ 5 ] = { x, ( 1.0f - bh ) * 0.5f, bw, bh, 1.0f };
		std::copy( t, t + 5, target[ i ] );
	};

	const float side = 0.17f;
	const float cam = 0.28f;
	const float narrowest = 0.04f;//lebar minimum kotak kamera
	//lebar presentasi 16:9 setinggi komposisi, dalam skala 0..1
	const float pw169 = fullH * ( 16.0f / 9.0f ) * h / w;
	const float toHeight = w / h * 9.0f / 16.0f;
	const float scaleW = Get( 1, BOX_SCALE ) * Get( 1, BOX_WIDTH );
	const float scaleH = Get( 1, BOX_SCALE ) * Get( 1, BOX_HEIGHT );
	bool presentationSized = false;
	const int preset = Option( PRESET, 7 );
	switch( preset )
	{
	case 1:
	case 2: {
		//kalau presentasi dilebarkan, kamera otomatis menyempit
		const bool camLeft = preset == 1;
		const float base = std::min( pw169, fullW - cam - gap );
		const float pw = std::min( base * scaleW, fullW - narrowest - gap );
		const float ph = base * toHeight;
		const float cw = fullW - pw - gap;
		place( camLeft ? 0 : 2, camLeft ? mx : mx + pw + gap, cw, ph );
		place( 1, camLeft ? mx + cw + gap : mx, pw, ph * scaleH );
		presentationSized = true;
		break;
	}
	case 3: {
		const float half = ( fullW - gap ) * 0.5f;
		const float ph = std::min( half * toHeight, fullH );
		place( 0, mx, half, ph );
		place( 2, mx + half + gap, half, ph );
		break;
	}
	case 4: {
		const float pw = std::min( pw169, fullW );
		place( 1, ( 1.0f - pw ) * 0.5f, pw, pw * toHeight );
		break;
	}
	case 5: place( 0, mx, fullW, fullH ); break;
	case 6: place( 2, mx, fullW, fullH ); break;
	default: {
		const float base = std::min( pw169, fullW - 2.0f * ( side + gap ) );
		const float pw = std::min( base * scaleW, fullW - 2.0f * ( narrowest + gap ) );
		const float ph = base * toHeight;
		const float sw = ( fullW - pw - 2.0f * gap ) * 0.5f;
		place( 0, mx, sw, ph );
		place( 1, mx + sw + gap, pw, ph * scaleH );
		place( 2, mx + sw + gap + pw + gap, sw, ph );
		presentationSized = true;
	}
	}

	for( int role = 0; role < 3; ++role )
	{
		float* const t = target[ role ];
		if( t[ 4 ] <= 0.0f )
			continue;
		if( role != 1 || !presentationSized )
		{
			const float bw = t[ 2 ] * Get( role, BOX_SCALE ) * Get( role, BOX_WIDTH );
			const float bh = t[ 3 ] * Get( role, BOX_SCALE ) * Get( role, BOX_HEIGHT );
			t[ 0 ] += ( t[ 2 ] - bw ) * 0.5f;
			t[ 1 ] += ( t[ 3 ] - bh ) * 0.5f;
			t[ 2 ] = bw;
			t[ 3 ] = bh;
		}
		t[ 0 ] += Get( role, BOX_X );
		t[ 1 ] -= Get( role, BOX_Y );//positif = ke bawah, sama seperti Resolume
		t[ 4 ] = Get( role, OPACITY );
	}
}

//Gerakkan kotak ke tujuannya dan terapkan transisi masuk
LayoutState CorpLayout::Animate( float w, float h )
{
	InputHub& hub = InputHub::Get();
	const auto now = std::chrono::steady_clock::now();
	const float dt = std::chrono::duration< float >( now - lastFrame ).count();
	lastFrame = now;
	//clip yang tidak tampil tidak dirender, jadi jeda panjang = clip baru saja diklik
	triggered = firstFrame || dt > 0.5f;
	firstFrame = false;
	if( triggered || replay )
	{
		introStart = now;
		hasPrevious = triggered && hub.GetLayout( this, previous );
		replay = false;
	}

	float target[ 3 ][ 5 ];
	for( int i = 0; i < 3; ++i )
	{
		//yang disembunyikan tetap di tempat terakhir lalu memudar
		std::copy( box[ i ], box[ i ] + 5, target[ i ] );
		target[ i ][ 4 ] = 0.0f;
	}
	ComputeLayout( w, h, target );
	const float rate = 2.0f + values[ SPEED ] * 18.0f;
	const float k = triggered ? 1.0f : 1.0f - std::exp( -rate * dt );
	LayoutState shown;
	for( int i = 0; i < 3; ++i )
	{
		//kotak yang baru muncul langsung di posisinya
		const bool appearing = box[ i ][ 4 ] < 0.01f;
		for( int j = 0; j < 5; ++j )
			box[ i ][ j ] += ( target[ i ][ j ] - box[ i ][ j ] ) * ( appearing && j < 4 ? 1.0f : k );
		std::copy( box[ i ], box[ i ] + 5, shown.box[ i ] );
	}

	int intro = Option( INTRO, NUM_INTROS );
	if( intro == INTRO_CONTINUE && !hasPrevious )
		intro = INTRO_FADE;
	const float elapsed = std::chrono::duration< float >( now - introStart ).count();
	for( int i = 0; i < 3 && intro != INTRO_NONE; ++i )
	{
		const float delay = intro == INTRO_CONTINUE ? 0.0f : values[ INTRO_DELAY ] * i;
		const float t = std::min( std::max( ( elapsed - delay ) / std::max( values[ INTRO_TIME ], 0.01f ), 0.0f ), 1.0f );
		const float e = 1.0f - ( 1.0f - t ) * ( 1.0f - t ) * ( 1.0f - t );
		if( t >= 1.0f )
			continue;
		float* const b = shown.box[ i ];
		auto from = [ e ]( float start, float end ) { return start + ( end - start ) * e; };
		switch( intro )
		{
		case INTRO_SIDES:
			if( i == 1 )
				b[ 1 ] = from( -b[ 3 ] - 0.05f, b[ 1 ] );
			else
				b[ 0 ] = from( i == 0 ? -b[ 2 ] - 0.05f : 1.05f, b[ 0 ] );
			break;
		case INTRO_BOTTOM:
			b[ 1 ] = from( -b[ 3 ] - 0.05f, b[ 1 ] );
			break;
		case INTRO_ZOOM: {
			const float scale = from( 0.6f, 1.0f );
			b[ 0 ] += b[ 2 ] * ( 1.0f - scale ) * 0.5f;
			b[ 1 ] += b[ 3 ] * ( 1.0f - scale ) * 0.5f;
			b[ 2 ] *= scale;
			b[ 3 ] *= scale;
			b[ 4 ] *= e;
			break;
		}
		case INTRO_CONTINUE: {
			const float* const old = previous.box[ i ];
			const bool wasShown = old[ 4 ] > 0.01f, isShown = b[ 4 ] > 0.01f;
			for( int j = 0; j < 4 && wasShown; ++j )
				b[ j ] = isShown ? from( old[ j ], b[ j ] ) : old[ j ];
			b[ 4 ] = from( old[ 4 ], b[ 4 ] );
			break;
		}
		default: b[ 4 ] *= e;
		}
	}
	hub.PutLayout( this, shown );
	return shown;
}

FFResult CorpLayout::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	const FFGLTextureStruct* clip = IS_SOURCE || pGL->numInputTextures < 1 ? nullptr : pGL->inputTextures[ 0 ];
	if( !IS_SOURCE && clip == nullptr )
		return FF_FAIL;

	GLint viewport[ 4 ];
	glGetIntegerv( GL_VIEWPORT, viewport );
	const float w = (float)viewport[ 2 ], h = (float)viewport[ 3 ];
	if( w < 1.0f || h < 1.0f )
		return FF_FAIL;

	InputHub& hub = InputHub::Get();
	hub.Touch();
	UpdateSourceNames( true );
	const LayoutState shown = Animate( w, h );

	//ambil gambar tiap sumber sekali saja, walaupun dipakai di beberapa kotak
	Picture pictures[ NUM_SOURCES ];
	bool fetched[ NUM_SOURCES ] = {};
	Picture picture[ 3 ];
	int kind[ 3 ], mode[ 3 ];
	float aspect[ 3 ], view[ 3 ][ 4 ], color[ 3 ][ 3 ];
	const float video = 16.0f / 9.0f, screen = w / h;
	for( int role = 0; role < 3; ++role )
	{
		const int source = Option( RoleParam( role, SOURCE ), NUM_SOURCES );
		const char* status = "Source";
		std::unique_lock< std::mutex > lock( filesMutex, std::defer_lock );
		if( source == SOURCE_FILE )
			lock.lock();
		aspect[ role ] = video;
		if( source < SOURCE_CAMERA )
			kind[ role ] = source == SOURCE_CLIP && clip ? 1 : 0;
		else
		{
			if( source == SOURCE_FILE )
				pictures[ source ] = GetFile( role, pGL->HostFBO );
			else if( !fetched[ source ] )
				pictures[ source ] = GetPicture( source, pGL->HostFBO );
			fetched[ source ] = true;
			picture[ role ] = pictures[ source ];
			kind[ role ] = !picture[ role ].texture ? 3 : picture[ role ].alpha ? 4 : 2;
			if( picture[ role ].texture )
				aspect[ role ] = picture[ role ].aspect;
			else if( source == SOURCE_FILE )
				status = !files[ role ].media ? "Choose File" : files[ role ].media->Failed() ? "File Error" : "Loading...";
			else if( source >= SOURCE_LAYER )
				status = "No Sender";
			else if( KindOf( source ) == INPUT_NDI && !hub.NdiAvailable() )
				status = "No NDI";
			else
				status = hub.Name( KindOf( source ), SlotOf( source ) ).empty() ? "Not Found" : "No Signal";
		}
		//masalah sinyal tampil di judul parameter; harus pendek supaya tidak terpotong
		SetParamDisplayName( RoleParam( role, SOURCE ), status, true );

		ShowFileControls( role, source == SOURCE_FILE, true );
		if( source == SOURCE_FILE && files[ role ].media && files[ role ].media->Duration() > 0.0 )
		{
			ReportPosition( role );
			SetParamDisplayName( RoleParam( role, FILE_POSITION ), TimeText( files[ role ].media->Position() ) + "/" + TimeText( files[ role ].media->Duration() ), true );
		}

		mode[ role ] = Option( RoleParam( role, MODE ), 3 );
		view[ role ][ 0 ] = std::max( Get( role, ZOOM ), 0.01f );
		view[ role ][ 1 ] = Get( role, MOVE_X );
		view[ role ][ 2 ] = -Get( role, MOVE_Y );
		view[ role ][ 3 ] = Get( role, MIRROR ) > 0.5f ? -1.0f : 1.0f;
		color[ role ][ 0 ] = Get( role, BRIGHTNESS );
		color[ role ][ 1 ] = Get( role, CONTRAST );
		color[ role ][ 2 ] = Get( role, SATURATION );
	}
	const bool fit = values[ CLIP_SIZE ] < 0.5f;

	ScopedShaderBinding shaderBinding( shader.GetGLID() );
	ScopedSamplerActivation sampler0( 0 );
	Scoped2DTextureBinding texture0( clip ? clip->Handle : 0 );
	ScopedSamplerActivation sampler1( 1 );
	Scoped2DTextureBinding texture1( picture[ 0 ].texture );
	ScopedSamplerActivation sampler2( 2 );
	Scoped2DTextureBinding texture2( picture[ 1 ].texture );
	ScopedSamplerActivation sampler3( 3 );
	Scoped2DTextureBinding texture3( picture[ 2 ].texture );

	shader.Set( "InputTexture", 0 );
	shader.Set( "TexA", 1 );
	shader.Set( "TexP", 2 );
	shader.Set( "TexB", 3 );
	if( clip )
	{
		const FFGLTexCoords maxUV = GetMaxGLTexCoords( *clip );
		shader.Set( "MaxUV", maxUV.s, maxUV.t );
	}
	shader.Set( "HasClip", clip ? 1 : 0 );
	glUniform3iv( shader.FindUniform( "Kind" ), 1, kind );
	glUniform3iv( shader.FindUniform( "Mode" ), 1, mode );
	glUniform4fv( shader.FindUniform( "View" ), 3, view[ 0 ] );
	glUniform3fv( shader.FindUniform( "Color" ), 3, color[ 0 ] );
	shader.Set( "Front", Option( FRONT, 3 ) );
	shader.Set( "Aspect", aspect[ 0 ], aspect[ 1 ], aspect[ 2 ] );
	shader.Set( "ClipSize", fit ? std::min( video / screen, 1.0f ) : 1.0f, fit ? std::min( screen / video, 1.0f ) : 1.0f );
	shader.Set( "Size", w, h );
	const char* const boxes[] = { "BoxA", "BoxP", "BoxB" };
	for( int role = 0; role < 3; ++role )
		glUniform4fv( shader.FindUniform( boxes[ role ] ), 1, shown.box[ role ] );
	shader.Set( "Alpha", shown.box[ 0 ][ 4 ], shown.box[ 1 ][ 4 ], shown.box[ 2 ][ 4 ] );
	shader.Set( "Radius", values[ RADIUS ] * 0.15f );
	shader.Set( "Border", values[ BORDER ] * 0.02f );
	quad.Draw();
	return FF_SUCCESS;
}

FFResult CorpLayout::DeInitGL()
{
	auto release = []( LiveTexture& target ) {
		glDeleteTextures( 2, target.planes );
		glDeleteTextures( 1, &target.rgba );
		if( target.fbo )
			glDeleteFramebuffers( 1, &target.fbo );
		target = LiveTexture();
	};
	for( auto& kind : live )
		for( LiveTexture& target : kind )
			release( target );
	for( FileSlot& file : files )
		release( file.texture );
	for( std::unique_ptr< SpoutInput >& spout : spouts )
	{
		if( spout )
			spout->Release();
		spout.reset();
	}
	shader.FreeGLResources();
	convertShader.FreeGLResources();
	quad.Release();
	return FF_SUCCESS;
}

FFResult CorpLayout::SetFloatParameter( unsigned int index, float value )
{
	if( index >= NUM_PARAMS )
		return FF_FAIL;
	std::lock_guard< std::mutex > lock( filesMutex );
	if( index == INTRO_REPLAY && value > 0.5f && values[ index ] <= 0.5f )
		replay = true;
	for( int role = 0; role < 3; ++role )
	{
		if( !files[ role ].media )
			continue;
		FileSlot& file = files[ role ];
		if( index == RoleParam( role, FILE_TRANSPORT ) && value != values[ index ] && std::lround( value ) == TRANSPORT_STOP )
			file.media->Seek( 0.0f );
		if( index == RoleParam( role, FILE_POSITION ) )
		{
			//Resolume bisa mengirim balik posisi yang baru kita laporkan
			for( unsigned int i = 0; i < std::min( file.reports, 8u ); ++i )
				if( std::fabs( file.reported[ i ] - value ) < 0.0001f )
					return FF_SUCCESS;
			file.lastSeek = std::chrono::steady_clock::now();
			file.media->Seek( value );
		}
	}
	values[ index ] = value;
	return FF_SUCCESS;
}

FFResult CorpLayout::SetTextParameter( unsigned int index, const char* value )
{
	std::lock_guard< std::mutex > lock( filesMutex );
	for( int role = 0; role < 3; ++role )
	{
		if( index != RoleParam( role, FILE_PATH ) )
			continue;
		FileSlot& file = files[ role ];
		const std::string path = value ? value : "";
		if( path != file.path )
		{
			if( file.media )
				file.media->Close();
			file.media.reset();
			file.path = path;
		}
		return FF_SUCCESS;
	}
	return FF_FAIL;
}

char* CorpLayout::GetTextParameter( unsigned int index )
{
	std::lock_guard< std::mutex > lock( filesMutex );
	for( int role = 0; role < 3; ++role )
		if( index == RoleParam( role, FILE_PATH ) )
		{
			files[ role ].text = files[ role ].path;
			return &files[ role ].text[ 0 ];
		}
	return nullptr;
}

float CorpLayout::GetFloatParameter( unsigned int index )
{
	return index < NUM_PARAMS ? values[ index ] : 0.0f;
}
