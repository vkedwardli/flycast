// Test only: the game's pictures as a video file (GDXSV_TEST_VIDEO in measure.h). The graphics card's video encoder gets each
// finished picture directly. Its time in the file is the emulated time at which it shows, so the speed of the PC doesn't matter.
#include <initguid.h>
#include "dx11_renderer.h"
#include "ui/measure.h"
#include <d3d10.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <cstdlib>
#include <deque>

namespace {

struct Picture
{
	u32 id;
	ComPtr<ID3D11Texture2D> texture;
};

class VideoFile
{
public:
	void add(ID3D11Device *device, Picture&& picture, int width, int height)
	{
		if (failed || (!writer && !start(device, width, height)))
			return;
		waiting.push_back(std::move(picture));
		write(false);
	}

	void end()
	{
		if (!writer)
			return;
		write(true);
		check(writer->Finalize(), "Finalize");
		NOTICE_LOG(RENDERER, "measure: video with %u pictures", pictures);
		writer.reset();
		failed = true;	// one file for each start of the program
	}

private:
	// A picture stays until the next one shows
	void write(bool all)
	{
		while (!waiting.empty())
		{
			u32 from, to;
			if (!measure_shows_at(waiting[0].id, from))
				return;
			if (waiting.size() >= 2) {
				if (!measure_shows_at(waiting[1].id, to))
					return;
			}
			else if (all)
				to = from + 735;
			else
				return;
			if (pictures == 0)
				first = from;
			if (to > from)
				write(waiting[0], time(from), time(to) - time(from));
			waiting.pop_front();
		}
	}

	void write(const Picture& picture, LONGLONG start, LONGLONG length)
	{
		ComPtr<IMFMediaBuffer> buffer;
		ComPtr<IMF2DBuffer> buffer2d;
		ComPtr<IMFSample> sample;
		DWORD size = 0;
		if (!check(MFCreateDXGISurfaceBuffer(IID_ID3D11Texture2D, picture.texture, 0, FALSE, &buffer.get()), "surface buffer")
				|| !check(buffer.as(buffer2d), "2D buffer")
				|| !check(buffer2d->GetContiguousLength(&size), "size")
				|| !check(buffer->SetCurrentLength(size), "length")
				|| !check(MFCreateSample(&sample.get()), "sample")
				|| !check(sample->AddBuffer(buffer), "add buffer")
				|| !check(sample->SetSampleTime(start), "time")
				|| !check(sample->SetSampleDuration(length), "duration")
				|| !check(writer->WriteSample(stream, sample), "WriteSample"))
			return;
		pictures++;
		MEASURE_TRACE("vid", picture.id);
	}

	bool start(ID3D11Device *device, int width, int height)
	{
		failed = true;
		wchar_t path[MAX_PATH];
		if (MultiByteToWideChar(CP_UTF8, 0, std::getenv("GDXSV_TEST_VIDEO"), -1, path, MAX_PATH) == 0)
			return false;
		CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		ComPtr<ID3D10Multithread> threads;	// the encoder reads the textures from its own threads
		if (check(device->QueryInterface(IID_PPV_ARGS(&threads.get())), "threads"))
			threads->SetMultithreadProtected(TRUE);

		UINT token = 0;
		ComPtr<IMFAttributes> options;
		ComPtr<IMFMediaType> in, out;
		if (!check(MFStartup(MF_VERSION, MFSTARTUP_FULL), "MFStartup")
				|| !check(MFCreateDXGIDeviceManager(&token, &manager.get()), "device manager")
				|| !check(manager->ResetDevice(device, token), "ResetDevice")
				|| !check(MFCreateAttributes(&options.get(), 3), "attributes"))
			return false;
		options->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
		options->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
		options->SetUnknown(MF_SINK_WRITER_D3D_MANAGER, manager);
		if (!check(MFCreateSinkWriterFromURL(path, nullptr, options, &writer.get()), "sink writer")
				|| !check(MFCreateMediaType(&out.get()), "media type")
				|| !check(MFCreateMediaType(&in.get()), "media type"))
			return false;
		for (IMFMediaType *type : { (IMFMediaType *)out, (IMFMediaType *)in })
		{
			type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
			type->SetGUID(MF_MT_SUBTYPE, type == (IMFMediaType *)out ? MFVideoFormat_H264 : MFVideoFormat_ARGB32);
			type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
			type->SetUINT64(MF_MT_FRAME_SIZE, ((UINT64)width << 32) | (UINT32)height);
			type->SetUINT64(MF_MT_FRAME_RATE, ((UINT64)60000 << 32) | 1001);
			type->SetUINT64(MF_MT_PIXEL_ASPECT_RATIO, ((UINT64)1 << 32) | 1);
		}
		out->SetUINT32(MF_MT_AVG_BITRATE, 40'000'000);
		if (!check(writer->AddStream(out, &stream), "AddStream")
				|| !check(writer->SetInputMediaType(stream, in, nullptr), "input type")
				|| !check(writer->BeginWriting(), "BeginWriting"))
		{
			writer.reset();
			return false;
		}
		failed = false;
		NOTICE_LOG(RENDERER, "measure: video %d x %d started", width, height);
		return true;
	}

	LONGLONG time(u32 sample) const {
		return (LONGLONG)(sample - first) * 10'000'000 / 44100;	// in units of 100 ns
	}

	static bool check(HRESULT hr, const char *what)
	{
		if (FAILED(hr))
			ERROR_LOG(RENDERER, "measure: video: %s failed: %x", what, (u32)hr);
		return SUCCEEDED(hr);
	}

	ComPtr<IMFDXGIDeviceManager> manager;
	ComPtr<IMFSinkWriter> writer;
	std::deque<Picture> waiting;
	DWORD stream = 0;
	u32 first = 0, pictures = 0;
	bool failed = false;
};

VideoFile file;

}	// namespace

void measure_video(u32 id)
{
	static const bool on = std::getenv("GDXSV_TEST_VIDEO") != nullptr;
	static u32 last;
	if (!on || id == 0 || id == last)
		return;
	last = id;
	DX11Renderer *dx11 = dynamic_cast<DX11Renderer *>(renderer);
	int width = 0, height = 0;
	if (dx11 == nullptr)
		return;
	Picture picture{ id, dx11->lastPicture(width, height) };
	if (picture.texture)
	{
		ComPtr<ID3D11Device> device;
		picture.texture->GetDevice(&device.get());
		file.add(device, std::move(picture), width, height);
	}
}

void measure_video_end() {
	file.end();
}
