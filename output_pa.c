/* 
 *  Squeezelite - lightweight headless squeezebox emulator
 *
 *  (c) Adrian Smith 2012-2015, triode1@btinternet.com
 *      Ralph Irving 2015-2026, ralph_irving@hotmail.com
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 * 
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

// Portaudio output

#include "squeezelite.h"

#if PORTAUDIO

#include <portaudio.h>

#if WIN
#ifndef PA18API
#include <pa_win_wasapi.h>
#endif
#define snprintf _snprintf
#endif

#if OSX && !defined(OSXPPC)
#include <pa_mac_core.h>
#endif

#if PA18API
typedef int PaDeviceIndex;
typedef double PaTime;

typedef struct PaStreamParameters
{
    PaDeviceIndex device;
    int channelCount;
    PaSampleFormat sampleFormat;
    PaTime suggestedLatency;

} PaStreamParameters;

static int paContinue=0; /* Signal that the stream should continue invoking the callback and processing audio. */
static int paComplete=1; /* Signal that the stream should stop invoking the callback and finish once all output */
			 /* samples have played. */

static unsigned paFramesPerBuffer = 4096;
static unsigned paNumberOfBuffers = 4;
#endif /* PA18API */

#if defined(ANDROID) && DSD
#define ANDROID_DSD 1
#include <sys/resource.h>
#else
#define ANDROID_DSD 0
#endif

// ouput device
static struct {
	unsigned rate;
	PaStream *stream;
#if ANDROID_DSD
	u8_t fmt;        // output.outfmt the open stream or writer's track was opened for
	bool dsd;        // a writer thread (dsd_writer, or pcm_writer) owns the output instead of pa.stream
#endif
} pa;

static log_level loglevel;

static bool running = true;
static bool fixed_volume = false;

extern struct outputstate output;
extern struct buffer *outputbuf;

#define LOCK   mutex_lock(outputbuf->mutex)
#define UNLOCK mutex_unlock(outputbuf->mutex)

extern u8_t *silencebuf;
#if DSD
extern u8_t *silencebuf_dsd;
#endif

void list_devices(void) {
	PaError err;
	int i;

	if ((err = Pa_Initialize()) != paNoError) {
		LOG_WARN("error initialising port audio: %s", Pa_GetErrorText(err));
		return;
	}
	
	printf("Output devices:\n");
#ifndef PA18API
	for (i = 0; i < Pa_GetDeviceCount(); ++i) {
		if (Pa_GetDeviceInfo(i)->maxOutputChannels > 1) {
			printf("  %i - %s [%s]\n", i, Pa_GetDeviceInfo(i)->name, Pa_GetHostApiInfo(Pa_GetDeviceInfo(i)->hostApi)->name);
		}
#else
	for (i = 0; i < Pa_CountDevices(); ++i) {
		printf("  %i - %s\n", i, Pa_GetDeviceInfo(i)->name);
#endif
	}
	printf("\n");
	
	if ((err = Pa_Terminate()) != paNoError) {
		LOG_WARN("error closing port audio: %s", Pa_GetErrorText(err));
	}
}

void set_volume(unsigned left, unsigned right) {
	if (fixed_volume) {
		LOCK;
		output.gainL = FIXED_ONE;
		output.gainR = FIXED_ONE;
		UNLOCK;
	} else {
		LOG_DEBUG("setting internal gain left: %u right: %u", left, right);
		LOCK;
		output.gainL = left;
		output.gainR = right;
		UNLOCK;
	}
}

static int pa_device_id(const char *device) {
	int len = strlen(device);
	int i;

	if (!strncmp(device, "default", 7)) {
#ifndef PA18API
		return Pa_GetDefaultOutputDevice();
#else
		return Pa_GetDefaultOutputDeviceID();
#endif
	}
	if (len >= 1 && len <= 2 && device[0] >= '0' && device[0] <= '9') {
		return atoi(device);
	}

#ifndef PA18API
#define DEVICE_ID_MAXLEN 256
	for (i = 0; i < Pa_GetDeviceCount(); ++i) {
		char tmp[DEVICE_ID_MAXLEN];
		snprintf(tmp, DEVICE_ID_MAXLEN, "%s [%s]", Pa_GetDeviceInfo(i)->name, Pa_GetHostApiInfo(Pa_GetDeviceInfo(i)->hostApi)->name);
		if (!strncmp(tmp, device, len)) {
#else
	for (i = 0; i < Pa_CountDevices(); ++i) {
		if (!strncmp(Pa_GetDeviceInfo(i)->name, device, len)) {
#endif
			return i;
		}
	}

	return -1;
}

#ifndef PA18API
static int pa_callback(const void *pa_input, void *pa_output, unsigned long pa_frames_wanted, 
					   const PaStreamCallbackTimeInfo *timeInfo, PaStreamCallbackFlags statusFlags, void *userData);

#else
static int pa_callback(void *pa_input, void *pa_output, unsigned long pa_frames_wanted, 
			   PaTimestamp outTime, void *userData);
#endif
bool test_open(const char *device, unsigned rates[], bool userdef_rates) {
	PaStreamParameters outputParameters;
	PaError err;
	unsigned ref[] TEST_RATES;
	int device_id, i, ind;
#if WIN
	PaWasapiStreamInfo wasapiInfo;
	const PaDeviceInfo * paDeviceInfo;
	const PaHostApiInfo *paHostApiInfo;

#endif
	if ((device_id = pa_device_id(device)) == -1) {
		LOG_INFO("device %s not found", device);
		return false;
	}

	outputParameters.device = device_id;
	outputParameters.channelCount = 2;
	outputParameters.sampleFormat = paInt32;
#ifndef PA18API
	outputParameters.suggestedLatency =
		output.latency ? (double)output.latency/(double)1000 : Pa_GetDeviceInfo(outputParameters.device)->defaultHighOutputLatency;
	outputParameters.hostApiSpecificStreamInfo = NULL;
#if WIN
	paDeviceInfo = Pa_GetDeviceInfo( outputParameters.device );
	paHostApiInfo = Pa_GetHostApiInfo ( paDeviceInfo->hostApi );

	if ( paHostApiInfo != NULL )
	{
		if ( paHostApiInfo->type == paWASAPI )
		{
			/* Use exclusive mode for WasApi device, default is shared */
			if (output.pa_hostapi_option == 1)
			{
				wasapiInfo.size = sizeof(PaWasapiStreamInfo);
				wasapiInfo.hostApiType = paWASAPI;
				wasapiInfo.version = 1;
				wasapiInfo.flags = paWinWasapiExclusive;
				outputParameters.hostApiSpecificStreamInfo = &wasapiInfo;
				LOG_INFO("opening WASAPI device in exclusive mode");
			}
		}
	}
#endif /* WIN */
#endif

	// check supported sample rates
	// Note use Pa_OpenStream as it appears more reliable than Pa_IsFormatSupported on some windows apis
	for (i = 0, ind = 0; ref[i]; ++i) {
#ifndef PA18API
		err = Pa_OpenStream(&pa.stream, NULL, &outputParameters, (double)ref[i],
			paFramesPerBufferUnspecified, paNoFlag, pa_callback, NULL);
#else
		err = Pa_OpenStream(&pa.stream, paNoDevice, 0, 0, NULL, outputParameters.device,
			outputParameters.channelCount, outputParameters.sampleFormat, NULL, (double)ref[i],
			paFramesPerBuffer, paNumberOfBuffers, paNoFlag, pa_callback, NULL);
#endif
		switch (err) {
			case paInvalidSampleRate:
				LOG_DEBUG("sample rate %u not supported", ref[i]);
				continue;
#if WIN && !defined (PA18API)
			/* Ignore these errors for device probe */
			case paUnanticipatedHostError:
				continue;

			case paInvalidDevice:
				continue;
#endif
#if SUN && defined (PA18API)
			/* Ignore this error during device probe */
			case paHostError:
				continue;
#endif
			case paNoError:
				Pa_CloseStream(pa.stream);
				if (!userdef_rates) {
					rates[ind++] = ref[i];
				}
				continue;

			default:	
				/* Any other error is a failure */
				LOG_WARN("error opening portaudio stream: %s (%d)", Pa_GetErrorText(err), err);
				return false;
		}
	}

	if (!rates[0] && !userdef_rates) {
		LOG_WARN("no available rate found");
		return false;
	}

	pa.stream = NULL;
	return true;
}

static void pa_stream_finished(void *userdata) {
	if (running) {
		LOG_INFO("stream finished");
		LOCK;
		output.pa_reopen = true;
		wake_controller();
		UNLOCK;
	}
}

#if ANDROID_DSD
static void dsd_writer_start(bool hold);
static void dsd_writer_stop(void);
static const char *fmt_name(dsd_format fmt);
extern void es_log_audio_owner(const char *when); // TEST BUILD (Eversolo), android.c
extern bool es_dac_taken(void);                     // android.c: the A8 gave its DAC to another source
extern void es_output_lost(void);                   // android.c: output off, LMS paused (es_watch)

// guarded by the output lock
static bool dsd_refused = false;     // the DAC refused DSD: PCM until the player restarts
static bool dsd_route_ok = true;     // the output route takes native DSD (output_route_pa)
static unsigned dsd_route_gen = 0;   // bumped at each route change, followed by the writer
static unsigned own_rates[MAX_SUPPORTED_SAMPLERATES]; // the player's rates, for the FiiO's own DAC
static bool pcm_track_refused = false; // the PCM AudioTrack failed: portaudio until the player restarts
static bool sas_refused = false;     // HiBy's track failed: the AudioTrack or portaudio until the player restarts
static bool sas_dsd_refused = false; // HiBy's DSD track failed: DSD as PCM until the player restarts
static bool pcm_sas = false;         // the PCM writer running uses HiBy's track, not a Java AudioTrack
static bool es_refused = false;      // Eversolo's sink failed: DSD as PCM until the player restarts
static bool es_native_refused = false; // it failed on native DSD ES_NATIVE_TRIES times running: DoP until the output goes off
static unsigned es_native_fails = 0; // its native DSD failures running, none after ES_NATIVE_GOOD_S of play
#define ES_NATIVE_TRIES 2            // native DSD failures running before later DSD tracks go as DoP
#define ES_NATIVE_GOOD_S 5           // seconds a native sink plays before its failure starts a new run
#define ES_LOSS_WAIT_MS 1000         // after a failed write, the time the A8 has to show its DAC went elsewhere
#define ES_LOSS_POLL_MS 20           // looked at that often meanwhile (es_watch's pass)
unsigned es_loss_wait_ms = ES_LOSS_WAIT_MS; // the harness shortens it
#define ES_RELEASE_MS 300            // after we close an AAudio output, the time the A8 has to let it go (0.13-0.18 s seen)
static bool es_pa_closed = false;    // _pa_open closed a portaudio stream that no sink open has waited for since
static u32_t es_pa_closed_at;        // when

bool pcm_track_on = false;           // set by android.c before output_init_pa: Android 8.1, see pcm_writer
bool sas_on = false;                 // set by android.c before output_init_pa: HiBy's own route, see pcm_writer
bool es_on = false;                  // set by android.c before output_init_pa: Eversolo's own sink, see pcm_writer
#define PCM_TRACK_MIN_RATE 48000     // the HiBy R5 plays 48k and up on a direct output, and mixes below it
#define PCM_TRACK_MAX_RATE 192000    // Android 8.1's Java AudioTrack refuses more
#define PCM_TRACK_MS 250             // the PCM AudioTrack's buffer
#define SAS_MIN_RATE 32000           // HiBy's offload output takes 32k-768k; the player offers up to 384k
#define SAS_MAX_RATE 384000

// called with the output lock held: whether a PCM stream at rate goes to HiBy's track
static bool pcm_sas_takes(unsigned rate) {
	return sas_on && !sas_refused && rate >= SAS_MIN_RATE && rate <= SAS_MAX_RATE;
}

// called with the output lock held: whether a PCM stream at rate goes to pcm_writer, not portaudio
static bool pcm_writer_takes(unsigned rate) {
	return pcm_sas_takes(rate) ||
		   (pcm_track_on && !pcm_track_refused && rate >= PCM_TRACK_MIN_RATE && rate <= PCM_TRACK_MAX_RATE);
}

// called with the output lock held, by android.c from the A8's DSD output setting: the format later DSD
// tracks go to Eversolo's sink in (dsd.c reads output.dsdfmt at each track start), native DSD or DoP.
// After the sink failed on DoP it stays at PCM until the player restarts; after it failed on native DSD
// (ES_NATIVE_TRIES times running) at DoP, until _es_native_may_return lets it go
dsd_format _es_dsd_format(bool native) {
	if (!es_refused) {
		output.dsdfmt = native && !es_native_refused ? DSD_U32_BE : DOP;
	}
	return output.dsdfmt;
}

// called with the output lock held, by android.c's es_watch each second while the A8 is set to Native and
// later DSD tracks go as DoP: whether native DSD may be asked for again. After the sink failed on it, only
// once the output has gone off (a pause, a stop, the DAC to another source): the play that failed stays on
// DoP, and the next one tries native DSD again. It used to stay on DoP until the player restarted, which
// left a whole evening's DSD on DoP with nothing to say so but the A8's 705.6k under DSD256 (ledger §A3
// EVERSOLO NATIVE NOT REGRESSED)
bool _es_native_may_return(void) {
	if (es_refused || output.dsdfmt != DOP) return false;
	if (es_native_refused) {
		if (output.state != OUTPUT_OFF) return false;
		es_native_refused = false;
		es_native_fails = 0;
	}
	return true;
}
#endif

static thread_type monitor_thread;
bool monitor_thread_running = false;

static void *pa_monitor() {
	bool output_off;

	LOCK;

	if (monitor_thread_running) {
		LOG_DEBUG("monitor thread already running");
		UNLOCK;
		return 0;
	}

	LOG_DEBUG("start monitor thread");

	monitor_thread_running = true;
	output_off = (output.state == OUTPUT_OFF);

	while (monitor_thread_running) {
		if (output_off) {
			if (output.state != OUTPUT_OFF) {
				LOG_INFO("output on");
				break;
			}
		} else {
			// this is a hack to partially support hot plugging of devices
			// we rely on terminating and reinitalising PA to get an updated list of devices and use name for output.device
#ifndef ANDROID
			LOG_INFO("probing device %s", output.device);
			Pa_Terminate();
			Pa_Initialize();
			pa.stream = NULL;
#endif
			if (pa_device_id(output.device) != -1) {
				LOG_INFO("device reopen");
				break;
			}
		}

		UNLOCK;
		sleep(output_off ? 1 : 5);
		LOCK;
	}

	LOG_DEBUG("end monitor thread");

	monitor_thread_running = false;
	pa.stream = NULL;

	_pa_open();

	UNLOCK;

	return 0;
}

void _pa_open(void) {
	PaStreamParameters outputParameters;
	PaError err = paNoError;
	int device_id;
#if WIN
	PaWasapiStreamInfo wasapiInfo;
	const PaDeviceInfo * paDeviceInfo;
	const PaHostApiInfo *paHostApiInfo;

#endif
	if (pa.stream) {
		PaStream *old_stream = pa.stream;
		pa.stream = NULL;

		// Pa_CloseStream can wait for an in-flight data callback, which needs this
		// mutex - so never close the stream while holding it
		UNLOCK;
		if ((err = Pa_CloseStream(old_stream)) != paNoError) {
			LOG_WARN("error closing stream: %s", Pa_GetErrorText(err));
		}
		LOCK;
#if ANDROID_DSD
		if (es_on) {
			es_pa_closed = true; // pcm_writer gives the A8 time to let it go before it opens the sink
			es_pa_closed_at = gettime_ms();
		}
#endif
	}

#if ANDROID_DSD
	if (pa.dsd) {
		dsd_writer_stop();
	}

	// After a stop the output comes on with the last track's format and rate still set, and the
	// next track's first frame at the head of the buffer: open for that track. Otherwise a FLAC after
	// a DSD track opens a native DSD track first, and the reverse opens PCM for a DSD track. The rate
	// goes with it, as a DSD frame rate opened as PCM (705.6k after DSD256) hangs the FiiO's DAC. The
	// track start then has nothing to change. A rate change alone is left as upstream has it, except on
	// an Eversolo, where every open switches the A8's DAC: the old rate's open lasted only until the
	// track start (DSD64 for 0.84 s before a DSD256 track, eversolo-13), so it opens for the next track.
	// Not while decode_newstream has O released: the next track's start is set, but next_* are still
	// the last stream's, or those of a track LMS flushed. The output then opens as it was, and the
	// track start reopens it.
	if (output.state != OUTPUT_OFF && output.track_start && output.track_start == outputbuf->readp &&
		!output.next_unset && (output.outfmt != output.next_fmt ||
							   (es_on && output.current_sample_rate != output.next_sample_rate))) {
		LOG_INFO("output opens for the next track: %s at %u", fmt_name(output.next_fmt), output.next_sample_rate);
		output.outfmt = output.next_fmt;
		output.current_sample_rate = output.next_sample_rate;
	}
#endif

#if ANDROID_DSD
	// TEST BUILD (Eversolo): which source the A8 thinks has the audio, at each open (android.c)
	if (es_on && output.state != OUTPUT_OFF) {
		es_log_audio_owner("at output open");
	}
#endif

	if (output.state == OUTPUT_OFF) {
		// we get called when transitioning to OUTPUT_OFF to create the probe thread
		// set err to avoid opening device and logging messages
		err = 1;

#if ANDROID_DSD
	} else if (output.outfmt == DSD_U16_LE || (output.outfmt == PCM && pcm_writer_takes(output.current_sample_rate))) {
		// native DSD goes to an AudioTrack, not portaudio, and so does PCM on Android 8.1 (pcm_writer)
		dsd_writer_start(false);
		output.error_opening = false;
		return;
	} else if (output.outfmt == DSD_U32_LE) {
		// native DSD through HiBy's track (pcm_writer); after it failed, the rest of this track is held
		// silent, and later ones are decoded to PCM
		dsd_writer_start(!sas_on || sas_dsd_refused);
		output.error_opening = false;
		return;
	} else if ((output.outfmt == DOP || output.outfmt == DSD_U32_BE) && es_on) {
		// DSD as DoP or native DSD through Eversolo's sink (pcm_writer). A first native DSD failure opens
		// it again; after a refusal (DoP once, native DSD ES_NATIVE_TRIES times running) the rest of this
		// track is held silent, and later ones go as DoP (after native DSD) or are decoded to PCM
		dsd_writer_start(es_refused || (output.outfmt == DSD_U32_BE && es_native_refused));
		output.error_opening = false;
		return;
#endif
	} else if ((device_id = pa_device_id(output.device)) == -1) {
		LOG_INFO("device %s not found", output.device);
		err = 1;

	} else {

		outputParameters.device = device_id;
		outputParameters.channelCount = 2;
		outputParameters.sampleFormat = paInt32;
#ifndef PA18API
		outputParameters.suggestedLatency =
			output.latency ? (double)output.latency/(double)1000 : Pa_GetDeviceInfo(outputParameters.device)->defaultHighOutputLatency;
		outputParameters.hostApiSpecificStreamInfo = NULL;
		
#endif
#if OSX && !defined(OSXPPC)
		/* enable pro mode which aims to avoid resampling if possible */
		/* command line controls pa_hostapi_option which is -1 if not specified, 0 or 1 - choose playnice if -1 or 1 */
		PaMacCoreStreamInfo macInfo;
		unsigned long streamInfoFlags;
	 	if (output.pa_hostapi_option) {
			LOG_INFO("opening device in PlayNice mode");
			streamInfoFlags = paMacCorePlayNice;
		} else {
			LOG_INFO("opening device in Pro mode");
			streamInfoFlags = paMacCorePro;
		}
		PaMacCore_SetupStreamInfo(&macInfo, streamInfoFlags);
		outputParameters.hostApiSpecificStreamInfo = &macInfo;
#endif
#if WIN
		paDeviceInfo = Pa_GetDeviceInfo( outputParameters.device );
		paHostApiInfo = Pa_GetHostApiInfo ( paDeviceInfo->hostApi );

		if ( paHostApiInfo != NULL )
		{
			if ( paHostApiInfo->type == paWASAPI )
			{
				/* Use exclusive mode for WasApi device, default is shared */
				if (output.pa_hostapi_option == 1)
				{
					wasapiInfo.size = sizeof(PaWasapiStreamInfo);
					wasapiInfo.hostApiType = paWASAPI;
					wasapiInfo.version = 1;
					wasapiInfo.flags = paWinWasapiExclusive;
					outputParameters.hostApiSpecificStreamInfo = &wasapiInfo;
					LOG_INFO("opening WASAPI device in exclusive mode");
				}
			}
		}
#endif
	}

	if (!err &&
#ifndef PA18API
		(err = Pa_OpenStream(&pa.stream, NULL, &outputParameters, (double)output.current_sample_rate, paFramesPerBufferUnspecified,
							 paPrimeOutputBuffersUsingStreamCallback | paDitherOff, pa_callback, NULL)) != paNoError) {
		LOG_WARN("error opening device %i - %s [%s] : %s", outputParameters.device, Pa_GetDeviceInfo(outputParameters.device)->name, 
				  Pa_GetHostApiInfo(Pa_GetDeviceInfo(outputParameters.device)->hostApi)->name, Pa_GetErrorText(err));
#else
		(err = Pa_OpenStream(&pa.stream, paNoDevice, 0, 0, NULL, outputParameters.device, outputParameters.channelCount,
							outputParameters.sampleFormat, NULL, (double)output.current_sample_rate, paFramesPerBuffer,
							paNumberOfBuffers, paDitherOff, pa_callback, NULL)) != paNoError) {
		LOG_WARN("error opening device %i - %s : %s", outputParameters.device, Pa_GetDeviceInfo(outputParameters.device)->name, 
				 Pa_GetErrorText(err));
#endif
	}

	if (!err) {
#ifndef PA18API
		LOG_INFO("opened device %i - %s [%s] at %u latency %u ms", outputParameters.device, Pa_GetDeviceInfo(outputParameters.device)->name,
				 Pa_GetHostApiInfo(Pa_GetDeviceInfo(outputParameters.device)->hostApi)->name,
				 (unsigned int)Pa_GetStreamInfo(pa.stream)->sampleRate, (unsigned int)(Pa_GetStreamInfo(pa.stream)->outputLatency * 1000));
#else
		LOG_INFO("opened device %i - %s at %u fpb %u nbf %u", outputParameters.device, Pa_GetDeviceInfo(outputParameters.device)->name,
				 (unsigned int)output.current_sample_rate, paFramesPerBuffer, paNumberOfBuffers);

#endif
		pa.rate = output.current_sample_rate;
#if ANDROID_DSD
		pa.fmt = output.outfmt;
#endif

#ifndef PA18API
		if ((err = Pa_SetStreamFinishedCallback(pa.stream, pa_stream_finished)) != paNoError) {
			LOG_WARN("error setting finish callback: %s", Pa_GetErrorText(err));
		}
	
		UNLOCK; // StartStream can call pa_callback in a sychronised thread on freebsd, remove lock while it is called

#endif
		if ((err = Pa_StartStream(pa.stream)) != paNoError) {
			LOG_WARN("error starting stream: %s", Pa_GetErrorText(err));
		}
#if ANDROID_DSD
		else {
			send_output_format_to_app(false, pa.rate);
		}
		if (es_on) {
			es_log_audio_owner(err ? "after a failed stream start" : "after the stream started");
		}
#endif

#ifndef PA18API
		LOCK;
#endif
	}

#if ANDROID_DSD
	if (err == paInvalidSampleRate && output.state != OUTPUT_OFF) {
		// AAudio refuses this rate outright (DSD converted to PCM above what the device takes, with no
		// resampler to bring it down), so no reopen can succeed and the monitor thread would retry it
		// without pause, starving the player. Hold the output instead: this track plays silent, the
		// next opens. On a FiiO the resampler brings such rates down first, so this is a safety net.
		LOG_WARN("rate %u cannot be opened: holding the output silent until the next track", output.current_sample_rate);
		pa.stream = NULL;
		dsd_writer_start(true);
		output.error_opening = false;
		return;
	}
#endif

	if (err && !monitor_thread_running) {
		vis_stop();

		// create a thread to check for output state change or device return
#if LINUX || OSX || FREEBSD
		pthread_create(&monitor_thread, NULL, pa_monitor, NULL);
#endif
#if WIN
		monitor_thread = CreateThread(NULL, OUTPUT_THREAD_STACK_SIZE, (LPTHREAD_START_ROUTINE)&pa_monitor, NULL, 0, NULL);
#endif
	}

	output.error_opening = !!err;
}

static u8_t *optr;

static int _write_frames(frames_t out_frames, bool silence, s32_t gainL, s32_t gainR, u8_t flags,
						 s32_t cross_gain_in, s32_t cross_gain_out, s32_t **cross_ptr) {
	
	if (!silence) {
		
		if (output.fade == FADE_ACTIVE && output.fade_dir == FADE_CROSS && *cross_ptr) {
			_apply_cross(outputbuf, out_frames, cross_gain_in, cross_gain_out, cross_ptr);
		}
		
		if (gainL != FIXED_ONE || gainR != FIXED_ONE || (flags & (MONO_LEFT | MONO_RIGHT))) {
			_apply_gain(outputbuf, out_frames, gainL, gainR, flags);
		}

		IF_DSD(
			if (output.outfmt == DOP) {
				update_dop((u32_t *) outputbuf->readp, out_frames, output.invert);
			} else if (output.outfmt != PCM && output.invert)
				dsd_invert((u32_t *) outputbuf->readp, out_frames);
		)

		memcpy(optr, outputbuf->readp, out_frames * BYTES_PER_FRAME);

	} else {

		u8_t *buf = silencebuf;

		IF_DSD(
			if (output.outfmt != PCM) {
				buf = silencebuf_dsd;
				if (output.outfmt == DOP) update_dop((u32_t *) buf, out_frames, false); // don't invert silence
			}
		)

		memcpy(optr, buf, out_frames * BYTES_PER_FRAME);
	}
	
	optr += out_frames * BYTES_PER_FRAME;

	return (int)out_frames;
}

#ifndef PA18API
static int pa_callback(const void *pa_input, void *pa_output, unsigned long pa_frames_wanted, 
					   const PaStreamCallbackTimeInfo *time_info, PaStreamCallbackFlags statusFlags, void *userData) {
#else
static int pa_callback(void *pa_input, void *pa_output, unsigned long pa_frames_wanted,PaTimestamp outTime, void *userData) {
#endif
	int ret;
	frames_t frames;

	optr = (u8_t *)pa_output;

	LOCK;

#if ANDROID_DSD
	if (pa.fmt != output.outfmt) {
		// this output has finished, but AAudio keeps calling until it closes: play silence, as the
		// buffer now holds the next track in another format (DSD played as PCM is loud static)
		memset(optr, 0, pa_frames_wanted * BYTES_PER_FRAME);
		UNLOCK;
		return paComplete;
	}
#endif

#ifndef PA18API
	if (time_info->outputBufferDacTime > time_info->currentTime) {
		// workaround for wdm-ks which can return outputBufferDacTime with a different epoch
		output.device_frames = (unsigned)((time_info->outputBufferDacTime - time_info->currentTime) * output.current_sample_rate);
	} else {
		output.device_frames = 0;
	}

#else
	output.device_frames = 0;
#endif
	output.updated = gettime_ms();
	output.frames_played_dmp = output.frames_played;

	do {
		frames = _output_frames(pa_frames_wanted);
		pa_frames_wanted -= frames;
#if ANDROID_DSD
		// the next track needs a different output: leave its frames for that one
		if (pa.fmt != output.outfmt || pa.rate != output.current_sample_rate) break;
#endif
	} while (pa_frames_wanted > 0 && frames != 0);

	if (pa_frames_wanted > 0) {
		LOG_DEBUG("pad with silence");
		memset(optr, 0, pa_frames_wanted * BYTES_PER_FRAME);
	}

	if (output.state == OUTPUT_OFF) {
		LOG_INFO("output off");
		ret = paComplete;
	} else if (pa.rate != output.current_sample_rate) {
		ret = paComplete;
#if ANDROID_DSD
	} else if (pa.fmt != output.outfmt) {
		ret = paComplete;
#endif
	} else {
		ret = paContinue;
	}

	UNLOCK;

#ifdef PA18API
	if ( ret == paComplete )
		pa_stream_finished (userData);
#endif
	return ret;
}

#if ANDROID_DSD
/*
 Native DSD output for Android players whose firmware has a DSD AudioTrack encoding (FiiO).
 A writer thread stands in for the portaudio callback: it pulls DSD_U16_LE frames with
 _output_frames(), packs them to the byte layout the DAC expects and writes them to the
 AudioTrack (android.c), which blocks and so paces the thread. A format, rate or state change
 ends the thread and asks for a reopen, as pa_stream_finished does for portaudio.
 */
extern bool dsd_track_open(unsigned rate, unsigned buffer_bytes, unsigned chunk_bytes);
extern bool dsd_track_write(const u8_t *buf, unsigned len);
extern unsigned dsd_track_position(void);
extern void dsd_track_close(void);

#define DSD_CHUNK_FRAMES 4096 // squeezelite frames per write

static thread_type dsd_thread;
static bool dsd_running = false;    // the writer's stop flag; it reads it without the lock, so atomic
static bool dsd_hold = false;       // the writer only holds the output, see _pa_open

// DSD_U16_LE frames hold rev(b0) << 24 | rev(b1) << 16 per channel, b0 the earliest byte.
// The DAC takes a 16-bit L/R interleave, each 16-bit pair little-endian, at every DSD rate
// (verified by ear on an M11 Plus at DSD64/128/256; a 32-bit interleave plays with hiss).
static void dsd_pack(const u32_t *in, u8_t *out, frames_t frames) {
	frames_t i;
	for (i = 0; i < frames; i++) {
		u32_t l = in[2 * i], r = in[2 * i + 1];
		*out++ = l >> 16; *out++ = l >> 24;
		*out++ = r >> 16; *out++ = r >> 24;
	}
}

// called with the lock held. The DAC refused DSD: later tracks decode to PCM (dsd.c reads
// output.dsdfmt at each track start), and the writer plays the rest of this one out as silence
// so the timeline and LMS stay in step. Reopening DSD instead would fail the same way.
static void dsd_fall_back(void) {
	if (!dsd_refused) {
		LOG_ERROR("native DSD output failed: DSD plays as PCM until the player restarts");
		dsd_refused = true;
		output.dsdfmt = PCM;
	}
}

static bool route_takes(const unsigned rates[], unsigned rate) {
	unsigned i;
	for (i = 0; i < MAX_SUPPORTED_SAMPLERATES && rates[i]; i++) {
		if (rates[i] == rate) return true;
	}
	return false;
}

// the output formats this player uses, for the log
static const char *fmt_name(dsd_format fmt) {
	return fmt == PCM ? "PCM" : fmt == DSD_U16_LE || fmt == DSD_U32_LE || fmt == DSD_U32_BE ? "native DSD" : "DoP";
}

// called with the lock held. Whether a track decoded for the old route, as fmt at rate (from its own
// rate raw, in the codec LMS sent it in), would not play right on the new route's rates. PCM: at a
// rate the route does not take, or resampled although the route takes its own rate. DSD sent as DSD,
// native or as PCM: at every route change, as native DSD into a USB DAC is silent, DSD as PCM where
// native DSD now plays is the wrong path, and its PCM rate was picked for the old route. DoP is left
// as upstream plays it
static bool track_stale(dsd_format fmt, unsigned rate, unsigned raw, char codec, const unsigned rates[]) {
	if (fmt == DSD_U16_LE || codec == 'd') {
		return true;
	}
	return fmt == PCM && rate && (!route_takes(rates, rate) || (raw && raw != rate && route_takes(rates, raw)));
}

// called with the lock held, the route just changed: whether a track in the buffer would not play
// right on the new route (track_stale). The buffer holds the rest of the track playing (current_*) up
// to track_start, and from there the next track, decoded ahead (next_*): LMS streams one track ahead
// at most, and a full flush clears track_start (just after it empties the buffer, so a change in that
// moment can judge the flushed track, and ask for a restart LMS, stopping or starting a track, does
// not need). While decode_newstream has the lock released, a new stream's rate is being picked from
// the rates before this change, so that stream is stale too. With nothing in the buffer and no stream
// starting there is nothing to judge
static bool route_stale(const unsigned rates[]) {
	if (output.next_unset) {
		LOG_INFO("route change while the next track's rate is picked for the old route: restart");
		return true;
	}
	if (_buf_used(outputbuf) && output.track_start != outputbuf->readp &&
		track_stale(output.outfmt, output.current_sample_rate, output.current_raw_rate, output.current_codec, rates)) {
		LOG_INFO("track playing (%s at %u, own rate %u, codec %c) does not suit the new route: restart",
				 fmt_name(output.outfmt), output.current_sample_rate, output.current_raw_rate,
				 output.current_codec ? output.current_codec : '?');
		return true;
	}
	if (output.track_start &&
		track_stale(output.next_fmt, output.next_sample_rate, output.next_raw_rate, output.next_codec, rates)) {
		LOG_INFO("next track, decoded ahead (%s at %u, own rate %u, codec %c), does not suit the new route: restart",
				 fmt_name(output.next_fmt), output.next_sample_rate, output.next_raw_rate,
				 output.next_codec ? output.next_codec : '?');
		return true;
	}
	return false;
}

// android.c, from the Java audio device callback: whether the route takes native DSD, and the
// PCM rates it takes. The FiiO's own DAC takes DSD; a USB DAC the FiiO routes to does not, and
// its HAL hides that: the DSD track writes fine into a USB output that never opens (silence), and
// at the unplug is moved back to the FiiO's DAC as PCM (static). While the route cannot take DSD,
// later tracks decode to PCM (dsd.c reads output.dsdfmt at each track start) and the writer drops
// its track; when it can again, the writer opens a fresh one.
// The FiiO also hands a PCM stream's rate to a USB DAC as it is, and a rate the DAC cannot take
// plays silent (the HAL retries the open). So while one is attached, dac_rates (highest first, 0
// terminated) replace the player's own, and later tracks are resampled to one of them (decoders
// read output.supported_rates at each track start). NULL restores the player's own.
// Returns whether a track in the buffer, decoded for the old route, would not play right on the new
// one (route_stale), so that Library has LMS stream the track playing again: LMS then streams the
// tracks after it again too, and they are all decoded for the new route.
bool output_route_pa(bool dsd_ok, const unsigned dac_rates[]) {
	const unsigned *rates = dac_rates ? dac_rates : own_rates;
	bool changed = false, stale = false;
	LOCK;
	if (dsd_route_ok != dsd_ok) {
		LOG_INFO("output route %s native DSD", dsd_ok ? "takes" : "does not take");
		dsd_route_ok = dsd_ok;
		dsd_route_gen++;
		changed = true;
	}
	output.dsdfmt = dsd_ok && !dsd_refused ? DSD_U16_LE : PCM;
	if (memcmp(output.supported_rates, rates, sizeof(output.supported_rates))) {
		char list[MAX_SUPPORTED_SAMPLERATES * 8] = "";
		unsigned i;
		memcpy(output.supported_rates, rates, sizeof(output.supported_rates));
		for (i = 0; i < MAX_SUPPORTED_SAMPLERATES && rates[i]; i++) {
			sprintf(list + strlen(list), " %u", rates[i]);
		}
		LOG_INFO("output rates (%s):%s", dac_rates ? "USB DAC" : "player", list);
		changed = true;
	}
	if (changed) {
		stale = route_stale(rates);
	}
	UNLOCK;
	return stale;
}

static bool dsd_open_track(unsigned rate) {
	if (dsd_track_open(rate / 2, rate / 2 * 8 / 4, DSD_CHUNK_FRAMES * 4)) { // track rate = DSD / 32; 0.25s buffer
		send_output_format_to_app(true, rate * 16);
		return true;
	}
	LOG_ERROR("native DSD output failed to open at %u", rate);
	LOCK;
	dsd_fall_back();
	UNLOCK;
	return false;
}

// The writer's track, opened when asked: returns whether it has one. Without one nothing reaches
// the DAC, so the app is told rate 0 rather than left on the last output's format
static bool dsd_writer_track(bool open, unsigned rate) {
	if (open && dsd_open_track(rate)) {
		return true;
	}
	send_output_format_to_app(false, 0);
	return false;
}

// called with the output lock held: the output needs reopening for what is now in the buffer.
// A hold ends at the next track as well, whatever its format.
static bool dsd_writer_done(bool hold, u32_t start_time) {
	return pa.fmt != output.outfmt || pa.rate != output.current_sample_rate ||
		   (hold && output.track_start_time != start_time);
}

static void *dsd_writer(void *arg) {
	static u32_t frames_buf[DSD_CHUNK_FRAMES * 2]; // one writer at a time: dsd_writer_stop joins it
	static u8_t packed[DSD_CHUNK_FRAMES * 4];
	unsigned rate = pa.rate;                   // squeezelite frame rate: DSD bit rate / 16, or the PCM rate on hold
	bool hold = dsd_hold;                      // consume the frames silently, never open a track
	u64_t written = 0;                         // squeezelite frames handed to the track
	u64_t track_base = 0;                      // written when the current track opened
	bool reopen = false;
	bool track = false;
	unsigned route_gen;
	bool route_ok;
	u32_t start_time;

	LOCK;
	route_gen = dsd_route_gen;
	route_ok = dsd_route_ok;
	start_time = output.track_start_time;
	UNLOCK;

	if (hold) {
		LOG_INFO("holding the output silent until the next track");
	} else if (!route_ok) {
		LOG_INFO("output route does not take native DSD: this track plays silent");
	}
	track = dsd_writer_track(!hold && route_ok, rate);

	while (__atomic_load_n(&dsd_running, __ATOMIC_ACQUIRE)) {
		frames_t wanted = DSD_CHUNK_FRAMES, got;
		u64_t played = track ? track_base + (u64_t)dsd_track_position() * 2 : written;
		bool moved = false;

		LOCK;
		output.device_frames = written > played ? (unsigned)(written - played) : 0;
		output.updated = gettime_ms();
		output.frames_played_dmp = output.frames_played;
		optr = (u8_t *)frames_buf;
		do {
			got = _output_frames(wanted);
			wanted -= got;
			if (dsd_writer_done(hold, start_time)) break;
		} while (wanted > 0 && got != 0);
		if (wanted > 0) {
			memset(optr, 0x69, wanted * BYTES_PER_FRAME); // DSD silence
		}
		if (output.state == OUTPUT_OFF || dsd_writer_done(hold, start_time)) {
			reopen = true;
		}
		if (!hold && dsd_route_gen != route_gen) {
			route_gen = dsd_route_gen;
			route_ok = dsd_route_ok;
			moved = true;
		}
		UNLOCK;

		if (moved) {
			// the HAL moved the track with the route and cannot be trusted with it: drop it, and
			// open a fresh one where DSD plays. Frames already in the old track are lost
			if (track) {
				dsd_track_close();
			}
			if (route_ok) {
				LOG_INFO("output route takes native DSD again: reopening at %u", rate);
			} else {
				LOG_INFO("output route does not take native DSD: rest of this track plays silent");
			}
			track = dsd_writer_track(route_ok, rate);
			track_base = written;
		}

		if (track) {
			dsd_pack(frames_buf, packed, DSD_CHUNK_FRAMES);
			if (!dsd_track_write(packed, DSD_CHUNK_FRAMES * 4)) {
				LOCK;
				dsd_fall_back();
				UNLOCK;
				dsd_track_close(); // a later route change opens a fresh one, never on top of this
				track = dsd_writer_track(false, rate);
			}
		} else {
			usleep((u64_t)DSD_CHUNK_FRAMES * 1000000 / rate); // the time the chunk would have played
		}
		written += DSD_CHUNK_FRAMES;
		if (reopen) break;
	}

	dsd_track_close();

	LOCK;
	if (reopen && __atomic_load_n(&dsd_running, __ATOMIC_ACQUIRE)) {
		// ended itself: hand the output back as portaudio does when its stream finishes
		LOG_INFO("%s finished", hold ? "output hold" : "DSD output");
		output.pa_reopen = true;
		wake_controller();
	}
	__atomic_store_n(&dsd_running, false, __ATOMIC_RELEASE);
	UNLOCK;
	return NULL;
}

/*
 PCM on Android 8.1 (pcm_track_on). The HiBy R5 plays 48k and up on a direct output with a 192 frame
 period, and OpenSL ES, which cannot set the size of the AudioTrack it plays through, gets the minimum
 there: 388 frames, about 2ms at 176.4k, which underran every few seconds. Java and OpenSL ES also stop
 at 192k. This thread writes the PCM, as dsd_writer writes DSD, to one of two tracks:
 - on the R5, HiBy's own (sas_on, android.c sas_track_*), from 32k to 384k, the way HiBy Music plays: on
   the R5's offload output, as 32-bit integers, which squeezelite's frames already are. Native DSD
   (DSD_U32_LE, up to DSD256) goes there too, see sas_dsd_pack;
 - otherwise a Java AudioTrack from 48k to 192k, as floats, with a PCM_TRACK_MS buffer. Below 48k the
   R5 mixes, and PCM stays on OpenSL ES, whose track there is a fast one (384 frames, at real-time
   priority) on the low latency output. A Java track cannot ask for that output and would go to the
   primary one, whose writer was the one stuck when the R5's driver deadlocked under AAudio.
 A failed open or write hands the stream to the next of HiBy's track, the Java one and portaudio,
 until the player restarts.
 On an Eversolo player (es_on) it also writes DSD to Eversolo's sink (android.c es_track_*), in the format
 the A8's DSD output setting gives (_es_dsd_format): as DoP, squeezelite's DOP frames, 32-bit words with
 the markers added in _write_frames, at the DSD rate / 16; or as native DSD, its DSD_U32_BE frames at the
 DSD rate / 32, see es_dsd_pack.
 */
extern bool pcm_track_open(unsigned rate, unsigned buffer_frames, unsigned chunk_frames);
extern bool pcm_track_write(const float *buf, unsigned frames);
extern int sas_track_open(unsigned rate, bool dsd);
extern bool sas_track_write(const u8_t *buf, unsigned bytes);
extern void sas_track_close(void);
extern int es_track_open(unsigned rate, bool native);
extern bool es_track_write(const u8_t *buf, unsigned bytes);
extern void es_track_close(void);
// Native DSD through HiBy's track: squeezelite's DSD_U32_LE frames hold, per channel,
// b0 << 24 | b1 << 16 | b2 << 8 | b3 (b0 the earliest byte, each byte MSB first). HiBy's track runs at
// the DSD rate / 32 and its HAL takes the bytes interleaved, earliest first, MSB first: L b0, R b0,
// L b1, R b1 ... (found by ear on the R5, dsdtest-28: every 32-bit word order played as static)
static void sas_dsd_pack(const u32_t *in, u8_t *out, frames_t frames) {
	frames_t i;
	unsigned k;
	for (i = 0; i < frames; i++, in += 2) {
		for (k = 0; k < 4; k++) {
			*out++ = in[0] >> (24 - 8 * k);
			*out++ = in[1] >> (24 - 8 * k);
		}
	}
}

// Native DSD through Eversolo's sink, as Eversolo's own squeezelite sends it: DSD_U32_BE (ledger §A3
// EVERSOLO DSD FOLLOWS ITS SETTING). The frames hold b0 << 24 ... b3 per channel as above, and the sink
// passes the bytes on untouched to the A8's XMOS DAC, which takes each 32-bit word with b0 first, as
// squeezelite's U32_BE packing writes it (output_pack.c). In place
static void es_dsd_pack(u32_t *buf, frames_t frames) {
	frames_t i;
	for (i = 0; i < frames * 2; i++) {
		buf[i] = __builtin_bswap32(buf[i]);
	}
}

#define SAS_AHEAD_S 10 // seconds HiBy's writes may run ahead of the clock (its buffers) before its track is judged dead

static void *pcm_writer(void *arg) {
	static u32_t frames_buf[DSD_CHUNK_FRAMES * 2]; // one writer at a time: dsd_writer_stop joins it
	static float floats[DSD_CHUNK_FRAMES * 2];
	static u8_t packed[DSD_CHUNK_FRAMES * BYTES_PER_FRAME];
	unsigned rate = pa.rate;
	bool sas = pcm_sas;                        // HiBy's track, else a Java AudioTrack
	bool dsd = pa.fmt == DSD_U32_LE;           // native DSD, through HiBy's track
	bool es = pa.fmt == DOP || pa.fmt == DSD_U32_BE; // through Eversolo's sink
	bool es_dsd = pa.fmt == DSD_U32_BE;        // native DSD through it, else DoP
	u64_t written = 0;                         // frames handed to the track
	u64_t played = 0;                          // frames it has played: the Java one's 32-bit playback head, unwrapped
	u64_t latency = 0;                         // HiBy's latency in frames: its track has no playback head
	u32_t head = 0;
	u32_t opened = gettime_ms();
	bool reopen = false, drain = false;
	bool ok;
	unsigned i;

	// the priority OpenSL ES runs its AudioTrack callback thread at (ANDROID_PRIORITY_AUDIO)
	if (setpriority(PRIO_PROCESS, 0, -16)) {
		LOG_DEBUG("PCM writer priority not raised: %s", strerror(errno));
	}

	if (es) {
		// a PCM track has just played through AAudio: the A8 lets go of that output 0.13-0.18 s after we
		// close it and refuses any open until then (createTrack -38). Opened 5 ms after, the sink was refused
		// at every PCM -> DSD switch and came back 1 s later, after the wait below for a failed write (ledger
		// §B EVERSOLO DSD256 STARTS RUN DRY, its (b) entry)
		u32_t since;
		LOCK;
		since = es_pa_closed ? gettime_ms() - es_pa_closed_at : ES_RELEASE_MS;
		es_pa_closed = false;
		UNLOCK;
		while (since < ES_RELEASE_MS) {
			if (!__atomic_load_n(&dsd_running, __ATOMIC_ACQUIRE)) return NULL; // stopped first: nothing opened
			usleep(ES_LOSS_POLL_MS * 1000);
			since += ES_LOSS_POLL_MS;
		}
	}

	if (es || sas) {
		int ms = es ? es_track_open(rate, es_dsd) : sas_track_open(rate, dsd);
		ok = ms >= 0;
		latency = ms > 0 ? (u64_t)ms * rate / 1000 : 0;
	} else {
		ok = pcm_track_open(rate, rate * PCM_TRACK_MS / 1000, DSD_CHUNK_FRAMES);
	}
	if (ok) {
		send_output_format_to_app(dsd || es, dsd || es_dsd ? rate * 32 : es ? rate * 16 : rate);
	}

	while (ok && __atomic_load_n(&dsd_running, __ATOMIC_ACQUIRE)) {
		frames_t wanted = DSD_CHUNK_FRAMES, got;

		if (es || sas) {
			played = written > latency ? written - latency : 0;
		} else {
			u32_t pos = dsd_track_position();
			played += (u32_t)(pos - head);
			head = pos;
		}

		LOCK;
		output.device_frames = written > played ? (unsigned)(written - played) : 0;
		output.updated = gettime_ms();
		output.frames_played_dmp = output.frames_played;
		optr = (u8_t *)frames_buf;
		do {
			got = _output_frames(wanted);
			wanted -= got;
			if (dsd_writer_done(false, 0)) break;
		} while (wanted > 0 && got != 0);
		if (wanted > 0 && es && !es_dsd) {
			// DoP silence, markers following on from the frames before it, as _write_frames makes it
			dsd_silence_frames((u32_t *)optr, wanted);
			update_dop((u32_t *)optr, wanted, false);
		} else if (wanted > 0) {
			memset(optr, dsd || es_dsd ? 0x69 : 0, wanted * BYTES_PER_FRAME); // DSD or PCM silence
		}
		if (output.state == OUTPUT_OFF) {
			reopen = true;
		} else if (dsd_writer_done(false, 0)) {
			reopen = drain = true; // the next track needs another output
		}
		UNLOCK;

		if (es) {
			if (es_dsd) {
				es_dsd_pack(frames_buf, DSD_CHUNK_FRAMES);
			}
			// a real AudioTrack write: it blocks until taken, so it paces the thread
			ok = es_track_write((u8_t *)frames_buf, DSD_CHUNK_FRAMES * BYTES_PER_FRAME);
		} else if (sas) {
			if (dsd) {
				sas_dsd_pack(frames_buf, packed, DSD_CHUNK_FRAMES);
			}
			ok = sas_track_write(dsd ? packed : (u8_t *)frames_buf, DSD_CHUNK_FRAMES * BYTES_PER_FRAME);
			// its write returns what was asked whatever the track did: one that does not play shows
			// as writes running ahead of the clock
			if (ok && written + DSD_CHUNK_FRAMES > (u64_t)(gettime_ms() - opened) * rate / 1000 + (u64_t)rate * SAS_AHEAD_S) {
				LOG_ERROR("HiBy track: writes run %u s ahead of the clock", SAS_AHEAD_S);
				ok = false;
			}
		} else {
			for (i = 0; i < DSD_CHUNK_FRAMES * 2; i++) { // as portaudio converts paInt32 to paFloat32
				floats[i] = (float)(s32_t)frames_buf[i] * (1.0f / 2147483648.0f);
			}
			ok = pcm_track_write(floats, DSD_CHUNK_FRAMES);
		}
		written += DSD_CHUNK_FRAMES;
		if (reopen) break;
	}

	if (ok && drain) {
		// closing the track drops what it holds: let the end of this one play out first
		u64_t left, most = es || sas ? rate : (u64_t)rate * PCM_TRACK_MS / 1000;
		if (es || sas) {
			left = latency;
		} else {
			u32_t pos = dsd_track_position();
			played += (u32_t)(pos - head);
			left = written > played ? written - played : 0;
		}
		if (left > most) left = most;
		usleep(left * 1000000 / rate + 20000);
	}
	if (es) {
		es_track_close();
	} else if (sas) {
		sas_track_close();
	} else {
		dsd_track_close();
	}

	if (!ok && es) {
		// the A8 shows a moment after our track died that its DAC went to another source (package.now, or
		// its play type, which es_watch reads and then turns the output off): wait for that before taking
		// the failure for the sink refusing the format
		u32_t waited = 0;
		bool gone = false;
		while (!gone && waited < es_loss_wait_ms && __atomic_load_n(&dsd_running, __ATOMIC_ACQUIRE)) {
			LOCK;
			gone = output.state == OUTPUT_OFF || es_dac_taken();
			UNLOCK;
			if (!gone) {
				usleep(ES_LOSS_POLL_MS * 1000);
				waited += ES_LOSS_POLL_MS;
			}
		}
	}

	LOCK;
	if (es_dsd && written >= (u64_t)rate * ES_NATIVE_GOOD_S) {
		es_native_fails = 0; // this sink played: a failure from here starts a new run
	}
	if (!ok && es && output.state == OUTPUT_OFF) {
		// the output went off as the write failed: es_watch saw the DAC go to another source (and paused
		// LMS), or LMS paused. Not the sink refusing the format
		LOG_INFO("Eversolo sink: its write failed as the output went off");
	} else if (!ok && es && es_dac_taken()) {
		// the A8 gave its DAC to one of its own sources, which kills our track: not a failed route. The
		// output goes off, so the reopen below waits for play instead of taking the DAC straight back
		// (android.c es_watch also pauses LMS)
		LOG_INFO("Eversolo sink: the DAC went to another source");
		es_output_lost();
	} else if (!ok && es_dsd && !es_native_refused) {
		if (++es_native_fails < ES_NATIVE_TRIES) {
			// the reopen below opens it again for this track, as native DSD
			LOG_ERROR("Eversolo sink failed on native DSD: it opens again, native DSD");
		} else {
			// later tracks go as DoP (dsd.c reads output.dsdfmt at each track start), until the output has
			// gone off and es_watch asks for native DSD again (_es_native_may_return)
			LOG_ERROR("Eversolo sink failed on native DSD %u times running: later DSD tracks play as DoP until the output goes off",
					  es_native_fails);
			es_native_refused = true;
			_es_dsd_format(false);
		}
	} else if (!ok && es) {
		// as dsd_fall_back: later tracks decode to PCM (dsd.c reads output.dsdfmt at each track start)
		if (!es_refused) {
			LOG_ERROR("Eversolo sink failed: DSD plays as PCM until the player restarts");
			es_refused = true;
			output.dsdfmt = PCM;
		}
	} else if (!ok && dsd && !sas_dsd_refused) {
		// as dsd_fall_back: later tracks decode to PCM (dsd.c reads output.dsdfmt at each track start)
		LOG_ERROR("HiBy DSD track failed: DSD plays as PCM until the player restarts");
		sas_dsd_refused = true;
		output.dsdfmt = PCM;
	} else if (!ok && sas && !dsd && !sas_refused) {
		LOG_ERROR("HiBy track failed: PCM plays through the AudioTrack or OpenSL ES until the player restarts");
		sas_refused = true;
	} else if (!ok && !sas && !pcm_track_refused) {
		LOG_ERROR("PCM AudioTrack failed: PCM plays through OpenSL ES until the player restarts");
		pcm_track_refused = true;
	}
	if ((reopen || !ok) && __atomic_load_n(&dsd_running, __ATOMIC_ACQUIRE)) {
		// ended itself: hand the output back as portaudio does when its stream finishes
		LOG_INFO("PCM output finished");
		output.pa_reopen = true;
		wake_controller();
	}
	__atomic_store_n(&dsd_running, false, __ATOMIC_RELEASE);
	UNLOCK;
	return NULL;
}

// called with the output lock held. hold: no output at all, the writer only paces the buffer
static void dsd_writer_start(bool hold) {
	bool pcm = !hold && (output.outfmt == PCM || output.outfmt == DSD_U32_LE || output.outfmt == DOP ||
						 output.outfmt == DSD_U32_BE); // pcm_writer
	pa.rate = output.current_sample_rate;
	pa.fmt = output.outfmt;
	pa.dsd = true;
	pcm_sas = pcm && (output.outfmt == DSD_U32_LE || pcm_sas_takes(pa.rate));
	dsd_hold = hold;
	__atomic_store_n(&dsd_running, true, __ATOMIC_RELEASE);
	if (hold) {
		LOG_INFO("output hold at %u", pa.rate);
	} else if (output.outfmt == DSD_U32_LE) {
		LOG_INFO("native DSD output at %u (DSD%u) through HiBy's track", pa.rate, pa.rate * 32 / 44100);
	} else if (output.outfmt == DSD_U32_BE) {
		LOG_INFO("native DSD output at %u (DSD%u) through Eversolo's sink", pa.rate, pa.rate * 32 / 44100);
	} else if (output.outfmt == DOP) {
		LOG_INFO("DoP output at %u (DSD%u) through Eversolo's sink", pa.rate, pa.rate * 16 / 44100);
	} else if (pcm) {
		LOG_INFO("PCM output at %u through %s", pa.rate, pcm_sas ? "HiBy's track" : "an AudioTrack");
	} else {
		LOG_INFO("native DSD output at %u (DSD%u)", pa.rate, pa.rate * 16 / 44100);
	}
	pthread_create(&dsd_thread, NULL, pcm ? pcm_writer : dsd_writer, NULL);
}

// called with the output lock held; the writer needs the lock to finish
static void dsd_writer_stop(void) {
	__atomic_store_n(&dsd_running, false, __ATOMIC_RELEASE);
	UNLOCK;
	pthread_join(dsd_thread, NULL);
	LOCK;
	pa.dsd = false;
}
#endif

void output_init_pa(log_level level, const char *device, unsigned output_buf_size, char *params, unsigned rates[], unsigned rate_delay,
                    unsigned idle, bool use_fixed_volume) {
	PaError err;
#ifndef PA18API
	unsigned latency = 0;
	int pa_hostapi_option = -1;

#else
	unsigned pa_frames = 0;
	unsigned pa_nbufs = 0;
#endif /* PA18API */
#ifndef PA18API
	char *l = next_param(params, ':');
	char *p = next_param(NULL, ':');

	if (l) latency = (unsigned)atoi(l);
	if (p) pa_hostapi_option = atoi(p);
#else
	char *t = next_param(params, ':');
	char *c = next_param(NULL, ':');
	if (t) pa_frames  = atoi(t);
	if (c) pa_nbufs = atoi(c);
#endif

	loglevel = level;
	fixed_volume = use_fixed_volume;

	LOG_INFO("init output");

	memset(&output, 0, sizeof(output));
#if ANDROID_DSD
	dsd_refused = false;
	pcm_track_refused = false;
	sas_refused = false;
	sas_dsd_refused = false;
	es_refused = false;
	es_native_refused = false;
	es_native_fails = 0;
	es_pa_closed = false;
	if (es_on) {
		LOG_INFO("DSD plays through Eversolo's sink");
	}
	if (sas_on) {
		LOG_INFO("PCM from %u to %u plays through HiBy's track", SAS_MIN_RATE, SAS_MAX_RATE);
	} else if (pcm_track_on) {
		LOG_INFO("PCM from %u up plays through an AudioTrack with a %u ms buffer", PCM_TRACK_MIN_RATE, PCM_TRACK_MS);
	}
#endif

#ifndef PA18API
	output.latency = latency;
	output.pa_hostapi_option = pa_hostapi_option;
#else
	if ( pa_frames != 0 )
		paFramesPerBuffer = pa_frames;
	if ( pa_nbufs != 0 )
		paNumberOfBuffers = pa_nbufs;
#endif /* PA18API */
	output.format = 0;
	output.start_frames = 0;
	output.write_cb = &_write_frames;
	output.rate_delay = rate_delay;
	pa.stream = NULL;

#ifndef PA18API
	LOG_INFO("requested latency: %u", output.latency);
#endif

	if ((err = Pa_Initialize()) != paNoError) {
		LOG_WARN("error initialising port audio: %s", Pa_GetErrorText(err));
		exit(0);
	}

	output_init_common(level, device, output_buf_size, rates, idle);
#if ANDROID_DSD
	memcpy(own_rates, output.supported_rates, sizeof(own_rates));
#endif

	LOCK;

	_pa_open();

	UNLOCK;
}

void output_close_pa(void) {
	PaError err;

	LOG_INFO("close output");

	LOCK;

	running = false;
	monitor_thread_running = false;

#if ANDROID_DSD
	if (pa.dsd) {
		dsd_writer_stop();
	}
#endif

	if (pa.stream) {
		if ((err = Pa_AbortStream(pa.stream)) != paNoError) {
			LOG_WARN("error closing stream: %s", Pa_GetErrorText(err));
		}
	}

	if ((err = Pa_Terminate()) != paNoError) {
		LOG_WARN("error closing port audio: %s", Pa_GetErrorText(err));
	}

	UNLOCK;

	output_close_common();
}

#if ANDROID_DSD
/*
 TEST BUILD (Eversolo glitch monitor, 2026-11-01): Simon hears an occasional short repeat in the A8's PCM output.
 Three sensors place one, each logged with the time and the track position:
 - the stream: es_mon_decoded looks for decoded frames that repeat frames up to MON_HISTORY_S earlier, so a repeat
   already in what LMS sends (SqueezeDSP, LMS, the service) is named, with when it will be heard;
 - our feed: es_mon_callback (pa_aaudio.c's data callback) counts AAudio's underruns on our stream and times the
   gaps between callbacks;
 - below us: es_mon_position (pa_aaudio.c, at each fresh timestamp) compares the frames the A8 reports played with
   the time passed: a jump there is the A8 playing more, or less, than the time allows.
 And two for gaps: es_mon_dry (output.c) counts the silence played while the output runs with its buffer empty,
 and at each gapless track change es_mon_decoded says how far ahead of its play the next track's audio arrived.
 es_mon_report (android.c's es_watch) logs them, and every minute while the output runs a summary: the sensors, the
 lowest buffer levels, and the process's memory, threads and open files (a leak shows as growth). None of it
 changes what is played. Eversolo only (es_on). Remove once the glitch is placed.
 */
#include <math.h>
#include <time.h>
#include <dirent.h>
extern struct decodestate decode;
extern struct streamstate stream;
extern struct buffer *streambuf;

#define MON_WIN 32             // frames a repeat is matched on, as a rolling hash
#define MON_ANCHOR_MASK 63     // a window whose hash has these bits clear is looked up: about one frame in 64
#define MON_TABLE_BITS 16      // anchors remembered, by hash
#define MON_HISTORY_S 2        // a repeat is looked for this far back
#define MON_MULT 0x9E3779B97F4A7C15ULL
#define MON_REPORT_MS 250
#define MON_SUMMARY_MS 60000
#define MON_JUMP_MS 2.0        // a play position this far off the clock between two timestamps is logged
#define MON_GAP_MS 100.0       // a gap between callbacks this long, and over 4 callback periods, is logged
                               // (the A8's legacy AAudio callbacks are uneven: 40-70 ms gaps, no underrun)
#define MON_TIGHT_S 1.0        // a next track arriving less than this ahead of its play is marked TIGHT

// what two threads share goes through these: relaxed atomics, as only the values matter
#define MON_GET(v)    __atomic_load_n(&(v), __ATOMIC_RELAXED)
#define MON_SET(v, x) __atomic_store_n(&(v), (x), __ATOMIC_RELAXED)
#define MON_ADD(v, x) __atomic_fetch_add(&(v), (x), __ATOMIC_RELAXED)
#define MON_TAKE(v)   __atomic_exchange_n(&(v), 0, __ATOMIC_RELAXED)

unsigned es_mon_summary_ms = MON_SUMMARY_MS; // the harness shortens it

// the decoder thread's, and decode_flush's under the decode lock
struct mon_anchor { u64_t hash, pos; };
static struct mon_anchor mon_table[1 << MON_TABLE_BITS];
static u64_t mon_keys[MON_WIN];
static bool mon_same_at[MON_WIN];
static u64_t mon_hash, mon_pow, mon_pos, mon_prev_key;
static unsigned mon_filled, mon_same;
static u64_t mon_run_first, mon_run_last, mon_run_offset;
static unsigned mon_run_anchors;
static u64_t mon_track_pos;      // mon_pos where the track being decoded starts
static u8_t *mon_track_ptr;      // its output.track_start
static unsigned mon_rate;        // its rate
static u64_t mon_end_pos;        // mon_pos at the end of the frames being scanned
static unsigned mon_end_buffered; // frames in the output buffer then
static unsigned mon_out_rate;    // the rate playing then
static u32_t mon_complete_ms;    // when the decoder last finished a stream
static u32_t mon_repeats;        // atomic: es_mon_report reads it

// the data callback's and output.c's (written), es_mon_report's (read and reset): atomic
static s64_t mon_cb_last_ns, mon_cb_gap_max_ns;
static u32_t mon_cb_count, mon_cb_frames;
static s32_t mon_xruns = -1;
static u32_t mon_pairs, mon_jumps, mon_pairs_skip;
static s64_t mon_dev_max_us, mon_jump_last_us, mon_jump_depth_us; // play position off the clock, our queue
static u64_t mon_dry_frames;

static s64_t mon_now_ns(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (s64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static u64_t mon_key(s32_t l, s32_t r) {
	u64_t x = ((u64_t)(u32_t)l << 32) | (u32_t)r;
	x ^= x >> 33;
	x *= 0xFF51AFD7ED558CCDULL;
	x ^= x >> 33;
	return x;
}

// called by decode_flush (a seek, a skip, a stop) under the decode lock: what came before is not compared with what follows
void es_mon_reset(void) {
	unsigned i;
	memset(mon_table, 0, sizeof(mon_table));
	mon_filled = mon_same = mon_run_anchors = 0;
	mon_hash = mon_pos = 0;
	mon_track_ptr = NULL;
	mon_track_pos = 0;
	for (mon_pow = 1, i = 1; i < MON_WIN; i++) mon_pow *= MON_MULT;
}

static void mon_run_close(void) {
	unsigned rate = mon_rate ? mon_rate : 44100;
	u64_t start = mon_run_first - MON_WIN; // the first frame of the first matching window
	u64_t frames = mon_run_last - start;
	u64_t at = start > mon_track_pos ? start - mon_track_pos : 0;
	// the buffer ahead of it: this track's frames before it at the track's rate, the rest at the rate playing
	u64_t ahead = mon_end_pos - start < mon_end_buffered ? mon_end_buffered - (mon_end_pos - start) : 0;
	u64_t own = min(ahead, at);
	double in_s = (double)own / rate + (double)(ahead - own) / (mon_out_rate ? mon_out_rate : rate);
	if (!mon_run_anchors) return;
	mon_run_anchors = 0;
	MON_ADD(mon_repeats, 1);
	LOG_INFO("Eversolo monitor: STREAM REPEAT: %.1f ms or more of the decoded audio repeats what came %.1f ms before it, "
			 "at %u:%04.1f in the track being decoded; heard in about %.1f s",
			 frames * 1000.0 / rate, mon_run_offset * 1000.0 / rate,
			 (unsigned)(at / rate / 60), fmod((double)at / rate, 60.0), in_s);
}

static void mon_frame(s32_t l, s32_t r) {
	u64_t key = mon_key(l, r), old = mon_keys[mon_pos % MON_WIN];
	bool same = mon_filled && key == mon_prev_key;
	mon_hash = (mon_filled >= MON_WIN ? mon_hash - old * mon_pow : mon_hash) * MON_MULT + key;
	if (mon_filled >= MON_WIN && mon_same_at[mon_pos % MON_WIN]) mon_same--;
	mon_keys[mon_pos % MON_WIN] = key;
	mon_same_at[mon_pos % MON_WIN] = same;
	if (same) mon_same++;
	mon_prev_key = key;
	mon_pos++;
	if (mon_filled < MON_WIN) {
		mon_filled++;
		return;
	}
	// digital silence, and anything that holds still, matches itself wherever it comes back (a run of it only ever
	// matches the frame before, under MON_WIN, so it is a stretch of it returning after music that needs this)
	if (mon_same > MON_WIN / 4 || (mon_hash & MON_ANCHOR_MASK)) return;
	{
		unsigned rate = mon_rate ? mon_rate : 44100;
		struct mon_anchor *e = &mon_table[mon_hash >> (64 - MON_TABLE_BITS)];
		u64_t offset = e->pos ? mon_pos - e->pos : 0;
		if (e->hash == mon_hash && e->pos && offset >= MON_WIN && offset <= (u64_t)rate * MON_HISTORY_S) {
			if (mon_run_anchors && offset == mon_run_offset) {
				mon_run_last = mon_pos;
				mon_run_anchors++;
			} else {
				mon_run_close();
				mon_run_first = mon_run_last = mon_pos;
				mon_run_offset = offset;
				mon_run_anchors = 1;
			}
		} else {
			mon_run_close();
		}
		e->hash = mon_hash;
		e->pos = mon_pos;
	}
}

// called by decode.c's decode thread under the decode lock, after each decode call, with where the output buffer's
// write pointer was before it: the frames in between are the ones just decoded
void es_mon_decoded(u8_t *from) {
	u8_t *to, *p;
	size_t bytes, n;
	bool pcm, next_track = false, running;
	double ahead_s = 0;
	if (!es_on) return;
	if (!mon_pow) es_mon_reset();
	if (decode.state == DECODE_COMPLETE) mon_complete_ms = gettime_ms(); // the decode thread's, under the decode lock
	LOCK;
	to = outputbuf->writep;
	bytes = to >= from ? (size_t)(to - from) : (size_t)(to - outputbuf->buf) + (size_t)(outputbuf->wrap - from);
	pcm = output.next_fmt == PCM;
#if PROCESS
	pcm = pcm && decode.direct;
#endif
	if (output.track_start && output.track_start != mon_track_ptr) {
		size_t into = output.track_start >= from ? (size_t)(output.track_start - from) :
					  (size_t)(output.track_start - outputbuf->buf) + (size_t)(outputbuf->wrap - from);
		mon_track_ptr = output.track_start;
		mon_track_pos = mon_pos + (into <= bytes ? into / BYTES_PER_FRAME : 0);
		// a gapless change: the next track's first audio, with what is left of the last one ahead of it
		running = output.state == OUTPUT_RUNNING;
		if (running && output.current_sample_rate) {
			size_t before = output.track_start >= outputbuf->readp ? (size_t)(output.track_start - outputbuf->readp) :
							(size_t)(output.track_start - outputbuf->buf) + (size_t)(outputbuf->wrap - outputbuf->readp);
			ahead_s = (double)(before / BYTES_PER_FRAME) / output.current_sample_rate;
			next_track = true;
		}
	}
	mon_rate = output.next_sample_rate;
	mon_out_rate = output.current_sample_rate;
	mon_end_buffered = _buf_used(outputbuf) / BYTES_PER_FRAME;
	UNLOCK;
	if (next_track) {
		if (mon_complete_ms) {
			LOG_INFO("Eversolo monitor: next track: its audio reached the buffer %.1f s before it plays, %.1f s after the "
					 "last track's stream ended%s", ahead_s, (gettime_ms() - mon_complete_ms) / 1000.0,
					 ahead_s < MON_TIGHT_S ? " (TIGHT)" : "");
		} else {
			LOG_INFO("Eversolo monitor: next track: its audio reached the buffer %.1f s before it plays%s", ahead_s,
					 ahead_s < MON_TIGHT_S ? " (TIGHT)" : "");
		}
		mon_complete_ms = 0;
	}
	if (!pcm || bytes % BYTES_PER_FRAME || bytes > outputbuf->size / 2) {
		// not PCM, or not frames this call wrote (a flush moved the pointer): start the window again
		mon_run_close();
		mon_filled = mon_same = 0;
		mon_hash = 0;
		return;
	}
	mon_end_pos = mon_pos + bytes / BYTES_PER_FRAME;
	// the frames stay where they are: the output reads behind the write pointer, and only this thread writes
	for (p = from; bytes; bytes -= n) {
		s32_t *f;
		if (p >= outputbuf->wrap) p = outputbuf->buf;
		n = min(bytes, (size_t)(outputbuf->wrap - p));
		for (f = (s32_t *)p; (u8_t *)f < p + n; f += 2) mon_frame(f[0], f[1]);
		p += n;
	}
}

// pa_aaudio.c: a data callback ran for frames; xruns is AAudio's underrun count for the stream (-1 unknown)
void es_mon_callback(s32_t frames, s32_t xruns) {
	s64_t now = mon_now_ns(), last = MON_GET(mon_cb_last_ns);
	if (last && now - last > MON_GET(mon_cb_gap_max_ns)) MON_SET(mon_cb_gap_max_ns, now - last);
	MON_SET(mon_cb_last_ns, now);
	MON_ADD(mon_cb_count, 1);
	MON_SET(mon_cb_frames, frames);
	MON_SET(mon_xruns, xruns);
}

// pa_aaudio.c: the stream (re)starts, so the next callback's gap and the first timestamps mean nothing
void es_mon_stream_start(void) {
	MON_SET(mon_cb_last_ns, 0);
	MON_SET(mon_pairs_skip, 3);
}

// pa_aaudio.c, at each fresh timestamp: played frames advanced by dpos while dns passed; depth = submitted - played
void es_mon_position(s64_t dpos, s64_t dns, double rate, s64_t depth) {
	s64_t dev_us = (s64_t)(((double)dpos - (double)dns * rate / 1e9) * 1e6 / rate);
	if (MON_GET(mon_pairs_skip)) {
		MON_ADD(mon_pairs_skip, -1);
		return;
	}
	MON_ADD(mon_pairs, 1);
	if (llabs(dev_us) > llabs(MON_GET(mon_dev_max_us))) MON_SET(mon_dev_max_us, dev_us);
	if (llabs(dev_us) >= (s64_t)(MON_JUMP_MS * 1000)) {
		MON_SET(mon_jump_last_us, dev_us);
		MON_SET(mon_jump_depth_us, (s64_t)(depth * 1e6 / rate));
		MON_ADD(mon_jumps, 1);
	}
}

// output.c, under the output lock: silence is played while the output runs with its buffer empty
void es_mon_dry(u32_t frames) {
	if (es_on) MON_ADD(mon_dry_frames, frames);
}

// this process's memory (kB), threads and open files, from /proc; -1 where not readable
static void mon_process(long *rss, long *peak, long *threads, long *files) {
	char line[128];
	FILE *f = fopen("/proc/self/status", "r");
	DIR *d;
	*rss = *peak = *threads = *files = -1;
	if (f) {
		while (fgets(line, sizeof(line), f)) {
			sscanf(line, "VmRSS: %ld", rss);
			sscanf(line, "VmHWM: %ld", peak);
			sscanf(line, "Threads: %ld", threads);
		}
		fclose(f);
	}
	if ((d = opendir("/proc/self/fd"))) {
		struct dirent *e;
		*files = 0;
		while ((e = readdir(d))) if (e->d_name[0] != '.') (*files)++;
		closedir(d);
		(*files)--; // the one opendir holds
	}
}

// android.c's es_watch, every pass: logs what the callback sensors saw, at most every MON_REPORT_MS
void es_mon_report(void) {
	static u32_t last_report, last_summary;
	static s32_t xruns_seen = 0, xruns_at_summary = 0;
	static u32_t jumps_seen, jumps_at_summary, cb_at_summary, pairs_at_summary, repeats_at_summary;
	static double gap_max_summary, dev_max_summary, dry_summary, out_min_s = -1;
	static long stream_min = -1, rss_first = -1;
	u32_t now = gettime_ms(), cb, frames_played;
	s32_t xruns = MON_GET(mon_xruns);
	u32_t jumps = MON_GET(mon_jumps);
	u64_t dry;
	double gap_ms, period_ms, track_s, out_s, dev_ms;
	unsigned rate;
	long stream_bytes;
	bool running;
	output_state ostate;
	if (now - last_report < MON_REPORT_MS) return;
	last_report = now;
	if (!last_summary) last_summary = now;
	LOCK;
	frames_played = output.frames_played;
	rate = output.current_sample_rate ? output.current_sample_rate : 44100;
	ostate = output.state;
	running = ostate == OUTPUT_RUNNING;
	out_s = (double)(_buf_used(outputbuf) / BYTES_PER_FRAME) / rate;
	UNLOCK;
	mutex_lock(streambuf->mutex);
	stream_bytes = (long)_buf_used(streambuf);
	mutex_unlock(streambuf->mutex);
	if (running) {
		if (out_min_s < 0 || out_s < out_min_s) out_min_s = out_s;
		if (stream_min < 0 || stream_bytes < stream_min) stream_min = stream_bytes;
	}
	track_s = (double)frames_played / rate;
	cb = MON_GET(mon_cb_count);
	gap_ms = MON_TAKE(mon_cb_gap_max_ns) / 1e6;
	period_ms = MON_GET(mon_cb_frames) * 1000.0 / rate;
	if (gap_ms > gap_max_summary) gap_max_summary = gap_ms;
	dev_ms = MON_TAKE(mon_dev_max_us) / 1000.0;
	if (fabs(dev_ms) > fabs(dev_max_summary)) dev_max_summary = dev_ms;
	dry = MON_TAKE(mon_dry_frames);
	if (dry) {
		// silence with the output still running is a gap; the silence before a stop at the end of play is not
		stream_state sstate;
		decode_state dstate;
		mutex_lock(streambuf->mutex);
		sstate = stream.state;
		mutex_unlock(streambuf->mutex);
		mutex_lock(decode.mutex);
		dstate = decode.state;
		mutex_unlock(decode.mutex);
		if (running) {
			dry_summary += dry * 1000.0 / rate;
			LOG_INFO("Eversolo monitor: OUTPUT RAN DRY: %.0f ms of silence played with the buffer empty, at %u:%04.1f "
					 "in the track; stream %s, decoder %s, stream buffer %ld KB", dry * 1000.0 / rate,
					 (unsigned)(track_s / 60), fmod(track_s, 60.0),
					 sstate == STREAMING_HTTP ? "receiving" : sstate == STREAMING_WAIT || sstate == SEND_HEADERS ||
					 sstate == RECV_HEADERS ? "connecting" : sstate == DISCONNECT ? "ended" : "stopped",
					 dstate == DECODE_RUNNING ? "running" : dstate == DECODE_COMPLETE ? "finished" :
					 dstate == DECODE_READY ? "ready" : "stopped", stream_bytes / 1024);
		}
	}
	if (xruns >= 0 && xruns < xruns_seen) xruns_seen = xruns_at_summary = 0; // a new stream counts from 0
	if (xruns > xruns_seen) {
		LOG_INFO("Eversolo monitor: OUR STREAM UNDERRAN (AAudio underruns %d -> %d), longest callback gap %.1f ms, "
				 "at %u:%04.1f in the track", xruns_seen, xruns, gap_ms, (unsigned)(track_s / 60), fmod(track_s, 60.0));
		xruns_seen = xruns;
	} else if (gap_ms >= MON_GAP_MS && gap_ms > 4 * period_ms) {
		LOG_INFO("Eversolo monitor: LATE CALLBACK: %.1f ms between two (one is %.1f ms of audio), no underrun, "
				 "at %u:%04.1f in the track", gap_ms, period_ms, (unsigned)(track_s / 60), fmod(track_s, 60.0));
	}
	if (jumps != jumps_seen) {
		LOG_INFO("Eversolo monitor: POSITION JUMP: the A8 reports %+.1f ms played against the clock (%u such), "
				 "our queue %.0f ms, at %u:%04.1f in the track", MON_GET(mon_jump_last_us) / 1000.0, jumps - jumps_seen,
				 MON_GET(mon_jump_depth_us) / 1000.0, (unsigned)(track_s / 60), fmod(track_s, 60.0));
		jumps_seen = jumps;
	}
	if (now - last_summary >= es_mon_summary_ms) {
		u32_t pairs = MON_GET(mon_pairs), repeats = MON_GET(mon_repeats);
		if (cb != cb_at_summary) {
			long rss, peak, threads, files;
			mon_process(&rss, &peak, &threads, &files);
			if (rss_first < 0) rss_first = rss;
			LOG_INFO("Eversolo monitor, last %u s: %u callbacks of %.1f ms, longest gap %.1f ms; underruns %d; "
					 "%u timestamps, largest position step off the clock %+.2f ms, jumps %u; stream repeats %u; "
					 "dry %.0f ms; lowest buffers: output %.1f s, stream %ld KB",
					 (now - last_summary) / 1000, cb - cb_at_summary, period_ms, gap_max_summary,
					 xruns >= 0 ? xruns - xruns_at_summary : -1, pairs - pairs_at_summary, dev_max_summary,
					 jumps - jumps_at_summary, repeats - repeats_at_summary, dry_summary, out_min_s,
					 stream_min >= 0 ? stream_min / 1024 : -1);
			LOG_INFO("Eversolo monitor: memory %ld MB (peak %ld MB, %+ld MB since the first summary), threads %ld, "
					 "open files %ld", rss >= 0 ? rss / 1024 : -1, peak >= 0 ? peak / 1024 : -1,
					 rss >= 0 && rss_first >= 0 ? (rss - rss_first) / 1024 : 0, threads, files);
		}
		last_summary = now;
		cb_at_summary = cb;
		pairs_at_summary = pairs;
		jumps_at_summary = jumps;
		repeats_at_summary = repeats;
		xruns_at_summary = xruns >= 0 ? xruns : 0;
		gap_max_summary = dev_max_summary = dry_summary = 0;
		out_min_s = -1;
		stream_min = -1;
	}
}
#endif

#endif // PORTAUDIO
