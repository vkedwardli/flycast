#include "audiostream.h"
#include "cfg/option.h"
#include "emulator.h"
#include "pacing/pacing.h"

#include <cmath>

static void registerForEvents();

struct SoundFrame { s16 l; s16 r; };

static SoundFrame Buffer[SAMPLE_COUNT];
static u32 writePtr;  // next sample index

static AudioBackend *currentBackend;
std::vector<AudioBackend *> *AudioBackend::backends;

static bool audio_recording_started;
static bool eight_khz;

AudioBackend *AudioBackend::getBackend(const std::string& slug)
{
	if (backends == nullptr)
		return nullptr;
	if (slug == "auto")
	{
		// Prefer sdl2 if available and avoid the null driver
		AudioBackend *sdlBackend = nullptr;
		AudioBackend *autoBackend = nullptr;
		for (auto backend : *backends)
		{
			if (backend->slug == "sdl2")
				sdlBackend = backend;
			if (backend->slug != "null" && autoBackend == nullptr)
				autoBackend = backend;
		}
		if (sdlBackend != nullptr)
			autoBackend = sdlBackend;
		if (autoBackend == nullptr)
			autoBackend = backends->front();
		INFO_LOG(AUDIO, "Auto-selected audio backend \"%s\" (%s).", autoBackend->slug.c_str(), autoBackend->getName().c_str());

		return autoBackend;
	}
	for (auto backend : *backends)
	{
		if (backend->slug == slug)
			return backend;
	}
	WARN_LOG(AUDIO, "WARNING: Audio backend \"%s\" not found!", slug.c_str());
	return nullptr;
}

// With the new frame pacing, the game doesn't wait for the sound. So the backend's buffer always holds some sound in reserve,
// for a frame that comes late, and has room for one that comes early. The sound follows the game's speed, and plays up to 0.5%
// faster or slower to keep the reserve.
constexpr float Reserve = 0.6f;		// of the buffer: 90% of the latency setting
constexpr u32 MinPacedBuffer = 2822;	// 64 ms

u32 AudioBackend::bufferSize()
{
	const u32 latency = config::AudioBufferSize;
	return pacing::enabled() ? std::max(latency * 3 / 2, MinPacedBuffer) : latency;
}

class RateControl
{
public:
	void reset() {
		*this = RateControl();
	}

	// Calls push for each frame to play
	template<typename F>
	void write(SoundFrame frame, F push)
	{
		std::copy(history + 1, history + 4, history);
		history[3] = frame;
		while (position < 1)
		{
			push(SoundFrame { interpolate(&SoundFrame::l), interpolate(&SoundFrame::r) });
			position += step;
		}
		position -= 1;
	}

	void update(float queueLevel)
	{
		constexpr float MaxChange = 0.005f;
		level += (queueLevel - level) * 0.05f;
		step = pacing::gameSpeed() / (1 + MaxChange * std::clamp(4 * (Reserve - level), -1.f, 1.f));
	}

private:
	SoundFrame history[4] {};
	double position = 0;	// between the two middle frames
	double step = 1;
	float level = Reserve;

	s16 interpolate(s16 SoundFrame::*channel) const
	{
		const float a = history[0].*channel, b = history[1].*channel, c = history[2].*channel, d = history[3].*channel;
		const float t = (float)position;
		const float v = b + 0.5f * t * (c - a + t * (2 * a - 5 * b + 4 * c - d + t * (3 * (b - c) + d - a)));
		return (s16)std::lround(std::clamp(v, -32768.f, 32767.f));
	}
};
static RateControl rateControl;
static const SoundFrame silence[SAMPLE_COUNT] {};
static bool starting;	// the game made no sound yet

static void pushPaced()
{
	u32 queued, capacity;
	if (currentBackend->getQueueLevel(queued, capacity) && capacity != 0)
	{
		if (starting || queued == 0)
			// The first sound, or the buffer ran dry: build up the reserve
			for (; queued < capacity * Reserve; queued += SAMPLE_COUNT)
				currentBackend->push(silence, SAMPLE_COUNT, false);
		starting = false;
		rateControl.update((float)(queued + SAMPLE_COUNT) / capacity);
	}
	currentBackend->push(Buffer, SAMPLE_COUNT, false);
}

static void playFrame(SoundFrame frame)
{
	Buffer[writePtr] = frame;
	if (++writePtr == SAMPLE_COUNT)
	{
		if (currentBackend != nullptr)
		{
			if (pacing::enabled())
				pushPaced();
			else
				currentBackend->push(Buffer, SAMPLE_COUNT, config::LimitFPS);
		}
		writePtr = 0;
	}
}

void WriteSample(s16 r, s16 l)
{
	const float volume = config::AudioVolume.dbPower();
	const SoundFrame frame { (s16)(l * volume), (s16)(r * volume) };
	if (pacing::enabled())
		rateControl.write(frame, playFrame);
	else
		playFrame(frame);
}

void InitAudio()
{
	registerForEvents();
	TermAudio();

	std::string slug = config::AudioBackend;
	currentBackend = AudioBackend::getBackend(slug);
	if (currentBackend == nullptr && slug != "auto")
	{
		slug = "auto";
		currentBackend = AudioBackend::getBackend(slug);
	}
	if (currentBackend != nullptr)
	{
		INFO_LOG(AUDIO, "Initializing audio backend \"%s\" (%s)...", currentBackend->slug.c_str(), currentBackend->getName().c_str());
		if (!currentBackend->init())
		{
			currentBackend = nullptr;
			if (slug != "auto")
			{
				WARN_LOG(AUDIO, "Audio driver %s failed to initialize. Defaulting to 'auto'", slug.c_str());
				slug = "auto";
				currentBackend = AudioBackend::getBackend(slug);
				if (!currentBackend->init())
					currentBackend = nullptr;
			}
		}
	}

	if (currentBackend == nullptr)
	{
		WARN_LOG(AUDIO, "Running without audio!");
		return;
	}
	if (pacing::enabled())
	{
		rateControl.reset();
		starting = true;
		// Starts the device. It takes its first parts at once, so the reserve comes later.
		currentBackend->push(silence, SAMPLE_COUNT, false);
	}

	if (audio_recording_started)
	{
		// Restart recording
		audio_recording_started = false;
		StartAudioRecording(eight_khz);
	}
}

void TermAudio()
{
	if (currentBackend == nullptr)
		return;

	// Save recording state before stopping
	bool rec_started = audio_recording_started;
	StopAudioRecording();
	audio_recording_started = rec_started;
	currentBackend->term();
	INFO_LOG(AUDIO, "Terminating audio backend \"%s\" (%s)...", currentBackend->slug.c_str(), currentBackend->getName().c_str());
	currentBackend = nullptr;
}

void StartAudioRecording(bool eight_khz)
{
	::eight_khz = eight_khz;
	if (currentBackend != nullptr)
		audio_recording_started = currentBackend->initRecord(eight_khz ? 8000 : 11025);
	else
		// might be called between TermAudio/InitAudio
		audio_recording_started = true;
}

u32 RecordAudio(void *buffer, u32 samples)
{
	if (!audio_recording_started || currentBackend == nullptr)
		return 0;
	return currentBackend->record(buffer, samples);
}

void StopAudioRecording()
{
	// might be called between TermAudio/InitAudio
	if (audio_recording_started && currentBackend != nullptr)
		currentBackend->termRecord();
	audio_recording_started = false;
}

static void registerForEvents()
{
	static bool done;
	if (done)
		return;
	done = true;
	// Empty the audio buffer when loading a state or terminating the game
	const auto& callback = [](Event, void *) {
		writePtr = 0;
	};
	EventManager::listen(Event::Terminate, callback);
	EventManager::listen(Event::LoadState, callback);
}


