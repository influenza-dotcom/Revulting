/* NetHack may be freely redistributed.  See license for details. */

#include <stdlib.h>
#include <string.h>

#include "SDL.h"
#include "SDL_mixer.h"


#include "vulture_win.h"
#include "vulture_gen.h"
#include "vulture_sound.h"
#include "vulture_opt.h"

/*******************************************************************/


std::vector<vulture_event_sound> vulture_event_sounds;
int vulture_n_background_songs;
int vulture_sound_inited = 0;
int vulture_intros_finished = 0;


/* Sound effects objects */
vulture_cached_sound *vulture_cached_sounds;
int vulture_oldest_cached_sound = 0;

/* Music objects */
/* CD-ROM support removed (SDL2 has no CD-ROM API) */


Mix_Music *vulture_current_music=NULL;

/*******************************************************************/

static void vulture_play_song(std::string midifilename);
static void vulture_play_cd_track(std::string cdtrackname);
static void vulture_play_sound(std::string wavefilename);
static int vulture_is_music_playing(void);
static void vac_init(void); /* s256: acoustics, below */

/*******************************************************************/


void vulture_init_sound(void)
{
	int i;

	if (vulture_sound_inited) return;

	if (SDL_InitSubSystem(SDL_INIT_AUDIO) == -1) {
		/* init failed */
		vulture_opts.play_effects = 0;
		vulture_opts.play_music = 0;
		vulture_sound_inited = 0;
		return;
	}

	if (Mix_OpenAudio(44100, AUDIO_S16SYS, 2, 4096) < 0) {
		vulture_opts.play_effects = 0;
		vulture_opts.play_music = 0;
		vulture_sound_inited = 0;
		return;
	}

	Mix_AllocateChannels(16); /* s74: footsteps + effects overlap */
	Mix_ReserveChannels(7);   /* s88/s96: 0 speech, 1-6 ambient loops */
	Mix_VolumeMusic(MIX_MAX_VOLUME * 55 / 100); /* s74: quieter music */
	vac_init(); /* s256: acoustics */

	/* Create the sound cache */
	vulture_cached_sounds = new vulture_cached_sound[V_MAX_CACHED_SOUNDS];
	for (i = 0; i < V_MAX_CACHED_SOUNDS; i++) {
		vulture_cached_sounds[i].chunk = NULL;
		vulture_cached_sounds[i].filename = "";
	}

	/* CD-ROM support removed (SDL2 has no CD-ROM API) */

	vulture_sound_inited = 1;
}



#include <ctype.h>

/* s74: whole-word match.  A pattern that starts (ends) with a letter
 * only matches where the message has no letter just before (after) it -
 * so [ cat] no longer fires inside "catch" and [store] not in "restore". */
static int vulture_sound_match(const char *str, const char *pat)
{
	size_t pl = strlen(pat);
	const char *p;
	int lb, rb;

	if (!pl)
		return 0;
	lb = isalpha((unsigned char) pat[0]);
	rb = isalpha((unsigned char) pat[pl - 1]);
	for (p = strstr(str, pat); p; p = strstr(p + 1, pat)) {
		if (lb && p > str && isalpha((unsigned char) p[-1]))
			continue;
		if (rb && isalpha((unsigned char) p[pl]))
			continue;
		return 1;
	}
	return 0;
}

/* tries to play a sound matching the given str */
void vulture_play_event_sound(const char * str)
{
	unsigned int i;


	/* search the configured sounds for one that matches str */
	for (i = 0; i < vulture_event_sounds.size(); i++) {
		if (vulture_sound_match(str, vulture_event_sounds[i].searchpattern)) {
      unsigned int effect_enum( rand()%vulture_event_sounds[i].filenames.size() );
			switch (vulture_event_sounds[i].soundtype)
			{
				case V_EVENT_SOUND_TYPE_SND:
					vulture_play_sound(vulture_event_sounds[i].filenames[effect_enum]);
					break;

				case V_EVENT_SOUND_TYPE_MUS:
					vulture_play_song(vulture_event_sounds[i].filenames[effect_enum]);
					break;

				case V_EVENT_SOUND_TYPE_CD_AUDIO:
					vulture_play_cd_track(vulture_event_sounds[i].filenames[effect_enum]);
					break;

				case V_EVENT_SOUND_TYPE_RANDOM_SONG:
					vulture_play_ambient_sound(1);
					break;
			}

			break;
		}
	}
}


static int vmz_zone = -1;     /* s74: current music zone, -1 = not started */
static int vmz_silenced = 0;  /* s89: the hero died - no more music */
static int vmz_volume = MIX_MAX_VOLUME * 55 / 100;
static int vmz_pending = -1;  /* s111: zone to start once the fade-out ends */

void vulture_play_ambient_sound(int force_play)
{
	int k;
	char tempbuffer[256];

	/* s74: once the game feeds music zones, it owns the background music */
	if (vmz_zone >= 0 || vmz_silenced)
		return;

	if ((!force_play) && (vulture_is_music_playing()))
		return;

	if (force_play)
		vulture_stop_music();

	k = (rand() >> 4) % vulture_n_background_songs;

	sprintf(tempbuffer, "nhfe_music_background%03d", k);
	vulture_play_event_sound(tempbuffer);
}


static void vulture_play_song(std::string midifilename)
{
	if (!vulture_opts.play_music)
		return;

	if (vulture_current_music)
		Mix_FreeMusic(vulture_current_music);

	vulture_current_music = Mix_LoadMUS(midifilename.c_str());
	Mix_FadeInMusic(vulture_current_music, 0, 1500); /* s111: no hard start */
}


static void vulture_play_cd_track(std::string cdtrackname)
{
	/* CD-ROM support removed (SDL2 has no CD-ROM API) */
	(void)cdtrackname;
}


/* s88: stereo position for the next vulture_play_sound() */
static int vsnd_pos_pending = 0;
static Sint16 vsnd_ang = 0;
static Uint8 vsnd_dist = 0;
static int vsnd_vol_pending = -1; /* s91: per-sound channel volume */
static int vsnd_muted = 0;        /* s91: window unfocused (s64) */
static int vsnd_dx = 0, vsnd_dy = 0; /* s256: where the next positioned sound comes from */
static int vsnd_dry = 0;             /* s256: the next sound stays dry (no room, no filter) */

/*
 * IMPLEMENTATION_LOG s256: acoustics.  The user: "we need acoustics, the game
 * lacks a lot of real atmosphere because the sound scape doesnt actually
 * reflect your environment at all".  The effects - your footsteps, blows,
 * spells, the creatures you hear, the water and the lava - now sound in the
 * space you stand in.  allmain.c measures it each turn (how far sound
 * carries in 16 directions, how much open floor it can fill, what kind of
 * place it is) and vulture_acoustics_env turns that into a reverb: its
 * length (a small stone room rings short, a hall long, a cavern longer), its
 * level, its brightness (the Mines' rough rock dull, cut stone bright), a
 * pre-delay, and early echoes off the nearest walls (a corridor's flutter).
 * Each effect channel runs vac_effect: its dry sound filtered (what you have
 * no line of sight to is muffled, quieter and heard more through the room's
 * echo; far sounds lose their top) and sent to the reverb, which
 * vac_postmix adds to the mix.  Speech (channel 0), the heartbeat and the
 * music stay dry.  Secret doors and corridors are walls to it.
 */
#include <math.h>

#define VAC_NCH 32       /* channels it can follow */
#define VAC_MAXF 16384   /* frames a mix callback may hold */
#define VAC_NC 8         /* comb filters a side */
#define VAC_NA 4         /* allpass filters a side */
#define VAC_CMAX 2048    /* a comb's longest line (48 kHz) */
#define VAC_AMAX 1024
#define VAC_PMAX 6000    /* pre-delay, up to 120 ms at 48 kHz */
#define VAC_EMAX 12000   /* early echoes, up to 250 ms at 48 kHz */

struct vac_rev_t {         /* a reverb's state (one runs live; the probe makes its own) */
	float comb[2][VAC_NC][VAC_CMAX];
	int clen[2][VAC_NC], cidx[2][VAC_NC];
	float cfs[2][VAC_NC], cfb[2][VAC_NC];
	float ap[2][VAC_NA][VAC_AMAX];
	int alen[2][VAC_NA], aidx[2][VAC_NA];
	float pre[VAC_PMAX];
	int pidx;
	float er[VAC_EMAX];
	int eidx;
	float rt, wet, damp, pre_s, tap_s[4], tap_g[4];
	int freq;
};

struct vac_chan_t {
	volatile float a, gain, send; /* the sound's filter (1: none), dry gain, send - as asked */
	float ca, cg, cs;             /* as running (eased toward those over a mix callback) */
	float lp[2];
	volatile int reg;
};

static vac_rev_t *vac_rev = NULL;     /* the live one */
static vac_chan_t vac_ch[VAC_NCH];
static float vac_send[VAC_MAXF * 2];  /* the reverb's input this callback */
static int vac_send_n = 0;
static int vac_ok = 0, vac_freq = 44100;
/* the room as last measured (vulture_acoustics_env): what the live reverb eases toward */
static volatile float vac_t_rt = 0.7f, vac_t_wet = 0.15f, vac_t_damp = 0.35f, vac_t_pre = 0.01f;
static volatile float vac_t_tap_s[4] = { 0.02f, 0.03f, 0.04f, 0.05f }, vac_t_tap_g[4] = { 0, 0, 0, 0 };
static volatile int vac_under = 0;    /* underwater: everything muffled */

static const int vac_ctune[VAC_NC] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 };
static const int vac_atune[VAC_NA] = { 556, 441, 341, 225 };

static void vac_rev_init(vac_rev_t *r, int freq)
{
	int c, k;
	double sc = freq / 44100.0;

	memset(r, 0, sizeof *r);
	r->freq = freq;
	for (c = 0; c < 2; c++) {
		for (k = 0; k < VAC_NC; k++) {
			r->clen[c][k] = (int) ((vac_ctune[k] + (c ? 23 : 0)) * sc);
			if (r->clen[c][k] >= VAC_CMAX)
				r->clen[c][k] = VAC_CMAX - 1;
		}
		for (k = 0; k < VAC_NA; k++) {
			r->alen[c][k] = (int) ((vac_atune[k] + (c ? 23 : 0)) * sc);
			if (r->alen[c][k] >= VAC_AMAX)
				r->alen[c][k] = VAC_AMAX - 1;
		}
	}
	r->rt = -1.0f;
}

/* the combs' feedback for a decay of rt seconds (to -60 dB) */
static void vac_rev_rt(vac_rev_t *r, float rt)
{
	int c, k;

	rt = rt < 0.1f ? 0.1f : rt > 6.0f ? 6.0f : rt;
	if (fabsf(rt - r->rt) < 0.003f)
		return;
	r->rt = rt;
	for (c = 0; c < 2; c++)
		for (k = 0; k < VAC_NC; k++)
			r->cfb[c][k] = (float) pow(10.0, -3.0 * r->clen[c][k] / (r->freq * (double) rt));
}

/* one frame: in (the send, stereo) -> out (the wet, stereo) */
static inline void vac_rev_frame(vac_rev_t *r, float inl, float inr, float *outl, float *outr)
{
	float in = (inl + inr) * 0.5f, x, erl = 0.0f, err = 0.0f, o[2];
	int c, k, d;

	/* the pre-delay */
	r->pre[r->pidx] = in;
	d = r->pidx - (int) (r->pre_s * r->freq);
	while (d < 0)
		d += VAC_PMAX;
	x = r->pre[d];
	if (++r->pidx >= VAC_PMAX)
		r->pidx = 0;
	/* early echoes off the nearest walls, side to side */
	r->er[r->eidx] = in;
	for (k = 0; k < 4; k++) {
		int e;

		if (r->tap_g[k] <= 0.0f)
			continue;
		e = r->eidx - (int) (r->tap_s[k] * r->freq);
		while (e < 0)
			e += VAC_EMAX;
		if (k & 1)
			err += r->er[e] * r->tap_g[k], erl += r->er[e] * r->tap_g[k] * 0.35f;
		else
			erl += r->er[e] * r->tap_g[k], err += r->er[e] * r->tap_g[k] * 0.35f;
	}
	if (++r->eidx >= VAC_EMAX)
		r->eidx = 0;
	/* the tail: parallel combs (damped), then allpasses - each side its own */
	x *= 0.07f; /* a middling room's tail ~3 dB under the dry sound, a cave's over it (freeverb's 0.015: 15 under) */
	for (c = 0; c < 2; c++) {
		float acc = 0.0f;

		for (k = 0; k < VAC_NC; k++) {
			float *b = r->comb[c][k], y = b[r->cidx[c][k]];

			r->cfs[c][k] = y * (1.0f - r->damp) + r->cfs[c][k] * r->damp;
			b[r->cidx[c][k]] = x + r->cfs[c][k] * r->cfb[c][k];
			if (++r->cidx[c][k] >= r->clen[c][k])
				r->cidx[c][k] = 0;
			acc += y;
		}
		for (k = 0; k < VAC_NA; k++) {
			float *b = r->ap[c][k], bo = b[r->aidx[c][k]];

			b[r->aidx[c][k]] = acc + bo * 0.5f;
			acc = bo - acc;
			if (++r->aidx[c][k] >= r->alen[c][k])
				r->aidx[c][k] = 0;
		}
		o[c] = acc;
	}
	*outl = o[0] * r->wet * 2.4f + erl * r->wet * 1.6f;
	*outr = o[1] * r->wet * 2.4f + err * r->wet * 1.6f;
}

static inline Sint16 vac_clamp(float v)
{
	return (Sint16) (v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : (int) v);
}

/* a channel's sound: filtered, given its gain, sent to the reverb */
static void SDLCALL vac_effect(int chan, void *stream, int len, void *udata)
{
	Sint16 *s = (Sint16 *) stream;
	int n = len / 4, i;
	vac_chan_t *c;
	float a0, a1, g0, g1, s0, s1;

	(void) udata;
	if (!vac_ok || chan < 0 || chan >= VAC_NCH)
		return;
	c = &vac_ch[chan];
	n = n > VAC_MAXF ? VAC_MAXF : n;
	a0 = c->ca, g0 = c->cg, s0 = c->cs;
	a1 = vac_under ? (c->a < 0.07f ? c->a : 0.07f) : c->a, g1 = c->gain, s1 = c->send;
	for (i = 0; i < n; i++) {
		float t = n > 1 ? (float) i / (n - 1) : 1.0f, a = a0 + (a1 - a0) * t, g = g0 + (g1 - g0) * t;
		float sd = s0 + (s1 - s0) * t, l = s[2 * i], r = s[2 * i + 1];

		c->lp[0] += a * (l - c->lp[0]), c->lp[1] += a * (r - c->lp[1]);
		l = c->lp[0] * g, r = c->lp[1] * g;
		s[2 * i] = vac_clamp(l), s[2 * i + 1] = vac_clamp(r);
		vac_send[2 * i] += l * sd, vac_send[2 * i + 1] += r * sd;
	}
	c->ca = a1, c->cg = g1, c->cs = s1;
	if (n > vac_send_n)
		vac_send_n = n;
}

static void SDLCALL vac_done(int chan, void *udata)
{
	(void) udata;
	if (chan >= 0 && chan < VAC_NCH)
		vac_ch[chan].reg = 0;
}

/* after the mix: the reverb of everything sent to it this callback, added */
static void SDLCALL vac_postmix(void *udata, Uint8 *stream, int len)
{
	Sint16 *s = (Sint16 *) stream;
	int n = len / 4, i, k;
	vac_rev_t *r = vac_rev;

	(void) udata;
	if (!vac_ok || !r)
		return;
	n = n > VAC_MAXF ? VAC_MAXF : n;
	{ /* the room eases toward the one last measured (over about half a second) */
		float e = 1.0f - (float) exp(-(double) n / r->freq / 0.45);

		vac_rev_rt(r, r->rt + (vac_t_rt - r->rt) * e);
		r->wet += (vac_t_wet - r->wet) * e;
		r->damp += (vac_t_damp - r->damp) * e;
		r->pre_s += (vac_t_pre - r->pre_s) * e;
		for (k = 0; k < 4; k++)
			r->tap_s[k] += (vac_t_tap_s[k] - r->tap_s[k]) * e, r->tap_g[k] += (vac_t_tap_g[k] - r->tap_g[k]) * e;
	}
	for (i = 0; i < n; i++) {
		float wl, wr;

		vac_rev_frame(r, vac_send[2 * i], vac_send[2 * i + 1], &wl, &wr);
		if (!vsnd_muted) /* s64: the window in the background - silent */
			s[2 * i] = vac_clamp(s[2 * i] + wl), s[2 * i + 1] = vac_clamp(s[2 * i + 1] + wr);
	}
	k = vac_send_n > n ? vac_send_n : n;
	memset(vac_send, 0, sizeof(float) * 2 * (size_t) (k > VAC_MAXF ? VAC_MAXF : k));
	vac_send_n = 0;
}

static void vac_init(void)
{
	int freq, chans;
	Uint16 fmt;

	if (vac_ok || getenv("VULTURE_NO_ACOUSTICS") || !Mix_QuerySpec(&freq, &fmt, &chans))
		return;
	if (fmt != AUDIO_S16SYS || chans != 2 || freq < 8000 || freq > 48000)
		return;
	vac_rev = new vac_rev_t;
	vac_rev_init(vac_rev, freq);
	vac_rev->wet = vac_t_wet, vac_rev->damp = vac_t_damp, vac_rev->pre_s = vac_t_pre;
	vac_rev_rt(vac_rev, vac_t_rt);
	vac_freq = freq;
	vac_ok = 1;
	Mix_SetPostMix(vac_postmix, NULL);
}

/* the filter, gain and send for the sound just started (or still looping) on
   ch: fc its cut-off in Hz (0: none), send its share of the reverb */
static void vac_attach(int ch, float fc, float gain, float send, bool fresh)
{
	vac_chan_t *c;
	float a;

	if (!vac_ok || ch < 0 || ch >= VAC_NCH)
		return;
	c = &vac_ch[ch];
	a = fc <= 0.0f || fc >= vac_freq * 0.45f ? 1.0f : 1.0f - (float) exp(-2.0 * 3.14159265358979 * fc / vac_freq);
	c->a = a, c->gain = gain, c->send = send;
	if (fresh || !c->reg) {
		c->ca = a, c->cg = gain, c->cs = send;
		c->lp[0] = c->lp[1] = 0.0f;
	}
	if (!c->reg && Mix_RegisterEffect(ch, vac_effect, vac_done, NULL))
		c->reg = 1;
}

extern "C" int vulture_acoustic_occluded(int dx, int dy); /* allmain.c */

/* a positioned sound's filter: muffled out of sight, its top lost with distance */
static void vac_attach_at(int ch, int dx, int dy, float vol, bool fresh)
{
	int d = abs(dx) > abs(dy) ? abs(dx) : abs(dy);

	if (vulture_acoustic_occluded(dx, dy))
		vac_attach(ch, 650.0f, 0.55f, 1.6f * vol, fresh);
	else
		vac_attach(ch, 17000.0f / (1.0f + 0.12f * d), 1.0f, (1.0f + 0.04f * d) * vol, fresh);
}

/*
 * s256: allmain.c, each turn - the place you stand in: area (open squares
 * sound can fill within 14, 450 at most), d (how far it carries in 16
 * directions, squares), flags (1 a cave, 2 Gehennom, 4 outdoors, 8 water
 * near, 16 underwater, 32 deaf)
 */
extern "C" void vulture_acoustics_env(int area, const double *d, int flags)
{
	static FILE *probe = NULL;
	double mfp = 0.0, w = 99.0, s, rt, wet, damp, near[4];
	int k, j;
	const double sq = 2.5 / 343.0; /* a square's width, in seconds of sound */

	if (!vac_ok)
		return;
	for (k = 0; k < 16; k++)
		mfp += d[k] / 16.0;
	for (k = 0; k < 8; k++) /* the narrowest way across */
		w = d[k] + d[k + 8] < w ? d[k] + d[k + 8] : w;
	s = sqrt((double) area) / 18.0;
	s = s > 1.3 ? 1.3 : s;
	rt = 0.3 + 1.6 * s + 0.04 * (mfp > 15.0 ? 15.0 : mfp);
	rt *= 0.6 + 0.4 * (w > 4.0 ? 4.0 : w) / 4.0; /* a narrow way rings short (and flutters) */
	damp = (flags & 1) ? 0.5 : (flags & 2) ? 0.42 : 0.3;
	if (flags & 8)
		damp -= 0.08; /* water near: brighter */
	wet = 0.10 + 0.09 * rt;
	if (flags & 4) /* outdoors: little comes back */
		rt = 0.6, wet *= 0.35, damp = 0.7;
	if (flags & 32)
		wet = 0.0;
	for (k = 0; k < 4; k++) /* the nearest walls, for the early echoes */
		near[k] = 99.0;
	for (k = 0; k < 16; k++) {
		double v = d[k];

		for (j = 0; j < 4; j++)
			if (v < near[j]) {
				double tmp = near[j];

				near[j] = v, v = tmp;
			}
	}
	vac_t_rt = (float) rt, vac_t_wet = (float) wet, vac_t_damp = (float) damp;
	vac_t_pre = (float) (mfp * sq * 0.5 < 0.004 ? 0.004 : mfp * sq * 0.5 > 0.06 ? 0.06 : mfp * sq * 0.5);
	for (k = 0; k < 4; k++) {
		bool far_ = near[k] > 30.0 || (flags & 4);

		vac_t_tap_s[k] = (float) (2.0 * (near[k] < 0.5 ? 0.5 : near[k]) * sq);
		vac_t_tap_s[k] = vac_t_tap_s[k] > 0.24f ? 0.24f : vac_t_tap_s[k];
		vac_t_tap_g[k] = far_ ? 0.0f : (float) (0.40 / (1.0 + 0.25 * near[k]));
	}
	vac_under = (flags & 16) != 0;
	if (getenv("VULTURE_SELFTEST_ACOUSTIC")) { /* probe: the room as heard */
		if (!probe)
			probe = fopen((std::string(getenv("VULTURE_SELFTEST")) + "\\acoustic.txt").c_str(), "a");
		if (probe) {
			fprintf(probe, "area %d mfp %.1f narrow %.1f flags %d -> rt %.2f wet %.2f damp %.2f pre %.0f ms taps %.0f/%.2f %.0f/%.2f\n",
				area, mfp, w, flags, rt, wet, damp, vac_t_pre * 1000.0, vac_t_tap_s[0] * 1000.0, vac_t_tap_g[0],
				vac_t_tap_s[1] * 1000.0, vac_t_tap_g[1]);
			fflush(probe);
		}
	}
}

/* probe: an impulse through a reverb set as the room now is - how long its
   tail takes to fall 30 dB, doubled (its RT60), logged */
extern "C" void vulture_acoustics_probe(void)
{
	vac_rev_t *r;
	double peak = 0.0, t30 = -1.0, e = 0.0, late = 0.0, dry = 0.0, early = 0.0;
	int i, n, win, past;
	FILE *f;

	if (!vac_ok || !getenv("VULTURE_SELFTEST"))
		return;
	r = new vac_rev_t;
	vac_rev_init(r, vac_freq);
	r->wet = vac_t_wet, r->damp = vac_t_damp, r->pre_s = vac_t_pre;
	for (i = 0; i < 4; i++)
		r->tap_s[i] = vac_t_tap_s[i], r->tap_g[i] = vac_t_tap_g[i];
	vac_rev_rt(r, vac_t_rt);
	n = vac_freq * 4, win = vac_freq / 50, past = vac_freq / 20; /* 20 ms windows; the tail from 50 ms */
	for (i = 0; i < n; i++) {
		float l, rr, in = i < 64 ? 20000.0f : 0.0f;
		double en;

		dry += 2.0 * (double) in * in;
		vac_rev_frame(r, in, in, &l, &rr);
		en = (double) l * l + (double) rr * rr;
		if (i >= past)
			late += en, e += en;
		else
			early += en;
		if (i >= past && (i - past + 1) % win == 0) { /* the tail's fall, from its loudest */
			if (e > peak)
				peak = e;
			else if (t30 < 0.0 && e < peak * 0.001)
				t30 = (double) (i + 1 - past) / vac_freq;
			e = 0.0;
		}
	}
	f = fopen((std::string(getenv("VULTURE_SELFTEST")) + "\\acoustic.txt").c_str(), "a");
	if (f) {
		fprintf(f, "impulse: asked rt %.2f, the tail fell 30 dB in %.2f s (rt60 ~%.2f); early echoes %.1f dB, "
			"tail %.1f dB of the dry\n",
			vac_t_rt, t30, t30 > 0 ? t30 * 2.0 : -1.0, 10.0 * log10(early / dry + 1e-12),
			10.0 * log10(late / dry + 1e-12));
		fclose(f);
	}
	delete r;
}

static void vulture_play_sound(std::string wavefilename)
{
	int i;
	int sound_exists;
	Mix_Chunk *chunk = NULL;

	if (!vulture_opts.play_effects) return;

	/* Check if the sound exists in the sound cache */
	sound_exists = 0;
	for (i = 0; i < V_MAX_CACHED_SOUNDS; i++)
		if (wavefilename == vulture_cached_sounds[i].filename) {
			sound_exists = 1;
			chunk = vulture_cached_sounds[i].chunk;
			break;
		}

	if (!sound_exists) {
		i = vulture_oldest_cached_sound;

		if (vulture_cached_sounds[i].chunk)
			Mix_FreeChunk(vulture_cached_sounds[i].chunk);

		vulture_cached_sounds[i].filename = wavefilename;

		vulture_cached_sounds[i].chunk = Mix_LoadWAV(wavefilename.c_str());
		chunk = vulture_cached_sounds[i].chunk;

		vulture_oldest_cached_sound++;
		if (vulture_oldest_cached_sound >= V_MAX_CACHED_SOUNDS)
			vulture_oldest_cached_sound = 0;
	}

	/* Play sound */
	{
		int ch = Mix_PlayChannel(-1, chunk, 0);

		/* s88: stereo position for vulture_sfx_at(); every other sound
		 * clears any position a previous sound left on this channel */
		if (ch >= 0) {
			{ /* s256: in the room you are in - a positioned one filtered by where it is */
				float vol = (vsnd_vol_pending >= 0 ? vsnd_vol_pending : MIX_MAX_VOLUME) / 128.0f
				            * (chunk ? chunk->volume : MIX_MAX_VOLUME) / 128.0f;

				if (vsnd_dry)
					vac_attach(ch, 0.0f, 1.0f, 0.0f, true);
				else if (vsnd_pos_pending)
					vac_attach_at(ch, vsnd_dx, vsnd_dy, vol, true);
				else
					vac_attach(ch, 0.0f, 1.0f, vol, true);
			}
			if (vsnd_pos_pending)
				Mix_SetPosition(ch, vsnd_ang, vsnd_dist);
			else
				Mix_SetPosition(ch, 0, 0);
			/* s91: channel volume for this sound (full unless asked),
			 * kept at 0 while the window is in the background */
			Mix_Volume(ch, vsnd_muted ? 0
			               : vsnd_vol_pending >= 0 ? vsnd_vol_pending
			               : MIX_MAX_VOLUME);
		}
	}
}


/* IMPLEMENTATION_LOG s64: mute while the game window is not focused
 * (alt-tabbed or minimised).  Volume, not pause: effects that fire while
 * away play silently instead of piling up, and music keeps its place.
 * Mix_Volume(-1) covers every channel, and SDL_mixer keeps channel and
 * music volume across new plays, so nothing else has to know. */
void vulture_focus_mute(int muted)
{
	int &is_muted = vsnd_muted; /* s91: shared with vulture_play_sound */
	int freq, chans;
	Uint16 fmt;

	if (muted == is_muted || !Mix_QuerySpec(&freq, &fmt, &chans))
		return;
	is_muted = muted;
	Mix_Volume(-1, muted ? 0 : MIX_MAX_VOLUME);
	Mix_VolumeMusic(muted ? 0 : vmz_volume); /* s74: zone volume */
}

/*
 * IMPLEMENTATION_LOG s74: location-driven music.  The game calls
 * vulture_music_zone() once per turn with where the hero is; a change
 * fades the new track in (shop music now hands back the moment you walk
 * out).  Shop music is quieter than the rest.  Ordinary dungeon levels
 * rotate calm tracks; the battle tracks only play during fights.
 */
enum { VMZ_DUNGEON, VMZ_SHOP, VMZ_TOWN, VMZ_MINES, VMZ_ORACLE, VMZ_HELL,
       VMZ_BATTLE, VMZ_COUNT };

static void vmz_start(int zone)
{
	static const char *const calm[] = { "ambient1.ogg", "ambient2.ogg",
		"aircaves.ogg", "earthcav.ogg", "watercav.ogg", "lament1.ogg",
		"lament2.ogg" };
	static const char *const battle[] = { "battle1.ogg", "battle2.ogg",
		"battle3.ogg" };
	const char *file;
	int loops = -1;

	switch (zone) {
	case VMZ_SHOP:   file = "shopping.ogg"; break;
	case VMZ_TOWN:   file = "town.ogg"; break;
	case VMZ_MINES:  file = "mines.ogg"; break;
	case VMZ_ORACLE: file = "oracle.ogg"; break;
	case VMZ_HELL:   file = "firecave.ogg"; break;
	case VMZ_BATTLE: file = battle[rand() % 3]; break;
	default:         file = calm[rand() % 7]; loops = 0; break;
	}
	vmz_volume = (zone == VMZ_SHOP) ? MIX_MAX_VOLUME * 30 / 100
	                                : MIX_MAX_VOLUME * 55 / 100;
	if (vulture_current_music) {
		Mix_HaltMusic();
		Mix_FreeMusic(vulture_current_music);
	}
	vulture_current_music = Mix_LoadMUS(
		vulture_make_filename(V_MUSIC_DIRECTORY, "", file).c_str());
	if (!vulture_current_music)
		return;
	Mix_VolumeMusic(vmz_volume);
	Mix_FadeInMusic(vulture_current_music, loops, zone == VMZ_BATTLE ? 400 : 2000);
}

/* s111: start a queued zone once the old track has faded out (called
   per turn and from the idle loop, so it never waits on a keypress) */
extern "C" void vulture_music_poll(void)
{
	if (vmz_pending < 0 || !vulture_sound_inited || vmz_silenced)
		return;
	if (Mix_PlayingMusic())
		return; /* still fading out */
	{
		int z = vmz_pending;

		vmz_pending = -1;
		vmz_start(z);
	}
}

extern "C" void vulture_music_zone(int zone)
{
	if (!vulture_sound_inited || !vulture_opts.play_music || vmz_silenced)
		return;
	if (zone < 0 || zone >= VMZ_COUNT)
		zone = VMZ_DUNGEON;
	if (zone != vmz_zone) {
		vmz_zone = zone;
		/* s111: fade the old track out, THEN fade the new one in (it used
		   to be cut dead) - battle music still cuts in fast */
		if (Mix_PlayingMusic()) {
			vmz_pending = zone;
			if (Mix_FadingMusic() != MIX_FADING_OUT)
				Mix_FadeOutMusic(zone == VMZ_BATTLE ? 350 : 1100);
		} else {
			vmz_pending = -1;
			vmz_start(zone);
		}
	} else if (vmz_pending >= 0) {
		vulture_music_poll();
	} else if (!Mix_PlayingMusic()) {
		vmz_start(zone); /* calm track ended: next one */
	}
}

/* s74: footsteps - four stone variants (quiet), or a splash in water */
extern "C" void vulture_sfx_footstep(int water)
{
	static Mix_Chunk *steps[4], *splash;
	static int loaded = 0;
	Mix_Chunk *c;

	if (getenv("VULTURE_SELFTEST")) { /* probe: s150 one per step */
		std::string fp = std::string(getenv("VULTURE_SELFTEST")) + "\\steps.txt";
		FILE *f = fopen(fp.c_str(), "a");

		if (f) {
			fprintf(f, "step %s\n", water ? "(splash)" : "");
			fclose(f);
		}
	}
	if (!vulture_sound_inited || !vulture_opts.play_effects)
		return;
	if (!loaded) {
		char name[16];
		int i;

		for (i = 0; i < 4; i++) {
			sprintf(name, "step%d.wav", i + 1);
			steps[i] = Mix_LoadWAV(vulture_make_filename(V_SOUND_DIRECTORY, "", name).c_str());
			if (steps[i])
				Mix_VolumeChunk(steps[i], MIX_MAX_VOLUME * 35 / 100);
		}
		splash = Mix_LoadWAV(vulture_make_filename(V_SOUND_DIRECTORY, "", "splash.wav").c_str());
		if (splash)
			Mix_VolumeChunk(splash, MIX_MAX_VOLUME * 45 / 100);
		loaded = 1;
	}
	c = water ? splash : steps[rand() % 4];
	if (c) {
		int ch = Mix_PlayChannel(-1, c, 0);

		if (ch >= 0) /* s256: your steps in the room you are in */
			vac_attach(ch, 0.0f, 1.0f, c->volume / 128.0f, true);
	}
}


void vulture_stop_music(void)
{
	if (vulture_current_music) Mix_FreeMusic(vulture_current_music);
	vulture_current_music = NULL;
}


#ifdef __EMSCRIPTEN__
#include <emscripten.h>

extern "C" {
EMSCRIPTEN_KEEPALIVE
int vulture_toggle_sound(void)
{
	static int muted = 0;
	if (muted) {
		Mix_Volume(-1, MIX_MAX_VOLUME);
		Mix_VolumeMusic(MIX_MAX_VOLUME);
		muted = 0;
	} else {
		Mix_Volume(-1, 0);
		Mix_VolumeMusic(0);
		muted = 1;
	}
	return muted;
}
}
#endif


static int vulture_is_music_playing(void)
{
	/* Check for external music files (MIDI or MP3) playing */
	if (Mix_PlayingMusic() > 0)
		return 1;

	/* No music playing */
	return 0;
}

/* s80: action sounds called straight from the game code (pick up, drop,
 * wield, armour, eat, quaff, read, zap, throw, loot, stairs, fall, pray) -
 * they play on the action itself, whatever the message says.  name is a
 * file in sound/ without ".wav". */
extern "C" void vulture_sfx(const char *name)
{
	char file[64];

	if (!vulture_sound_inited || !vulture_opts.play_effects || !name)
		return;
	snprintf(file, sizeof file, "%s.wav", name);
	/* s257: the interface's own sounds (clicks, order marks, prompts, toasts,
	   the spotted / alert stingers, the level-up jingle) are not in the room
	   you stand in - they stay dry */
	{
		static const char *const ui[] = { "chime", "card_whoosh", "aim_ready", "aim_fire", "status_bad",
		                                  "rest_done", "rest_start", "amove_go", "gain", "search_ping",
		                                  "skill_up", "wake_q", "sleeper_spot", "spotted", "alert" };
		size_t k;

		vsnd_dry = !strncmp(name, "ui_", 3) || !strncmp(name, "mk_", 3);
		for (k = 0; k < sizeof ui / sizeof *ui && !vsnd_dry; k++)
			vsnd_dry = !strcmp(name, ui[k]);
	}
	vulture_play_sound(vulture_make_filename(V_SOUND_DIRECTORY, "", file));
	vsnd_dry = 0;
}

/*
 * IMPLEMENTATION_LOG s88: stereo.  A map offset from the hero (dx, dy) is
 * turned into an angle the way the map is drawn on screen - isometric, and
 * through the current view rotation - so "to the left on screen" is heard
 * on the left.  0 = straight up the screen, 90 = right.  Distance: ~22 per
 * square, 255 max.
 */
extern int vulture_view_rot;

static void vsnd_dir(int dx, int dy, Sint16 *ang, Uint8 *dist)
{
	int a = dx, b = dy, r, t;
	double sx, sy, deg, d;

	for (r = (4 - (vulture_view_rot & 3)) & 3; r > 0; r--) {
		t = a;
		a = -b;
		b = t;
	}
	sx = a - b;                 /* screen x per V_MAP_XMOD */
	sy = (a + b) * 22.0 / 56.0; /* screen y, same units (YMOD/XMOD) */
	deg = (sx == 0 && sy == 0) ? 0.0 : atan2(sx, -sy) * 180.0 / 3.14159265358979;
	if (deg < 0)
		deg += 360.0;
	*ang = (Sint16) deg;
	d = sqrt((double) (dx * dx + dy * dy)) * 22.0;
	*dist = (Uint8) (d > 250.0 ? 250.0 : d);
}

/* a one-shot effect heard from map offset (dx, dy) relative to the hero */
extern "C" void vulture_sfx_at(const char *name, int dx, int dy)
{
	char file[64];

	if (!vulture_sound_inited || !vulture_opts.play_effects || !name)
		return;
	snprintf(file, sizeof file, "%s.wav", name);
	vsnd_dir(dx, dy, &vsnd_ang, &vsnd_dist);
	vsnd_dx = dx, vsnd_dy = dy; /* s256 */
	vsnd_pos_pending = 1;
	vulture_play_sound(vulture_make_filename(V_SOUND_DIRECTORY, "", file));
	vsnd_pos_pending = 0;
}

/*
 * s88: environmental loops on reserved channels 1-5 (lava, water, fountain,
 * sink, wind).  The game calls this every turn with the nearest known
 * source of each kind; a loop fades in when one appears, follows it around
 * the stereo field, and fades out when it's gone.
 */
#define VAMB_N 6
static const char *const vamb_file[VAMB_N] = {
	"amb_lava.wav", "amb_water.wav", "amb_fountain.wav", "amb_sink.wav",
	"amb_wind.wav", "amb_heart.wav" /* s96: low-HP heartbeat */
};
static const int vamb_vol[VAMB_N] = { 80, 55, 60, 50, 45, 100 }; /* of 128 */
static Mix_Chunk *vamb_chunk[VAMB_N];
static int vamb_on[VAMB_N];

extern "C" void vulture_ambient(int type, int present, int dx, int dy)
{
	int ch = 1 + type;
	Sint16 ang;
	Uint8 dist;

	if (type < 0 || type >= VAMB_N || !vulture_sound_inited)
		return;
	if (!present || !vulture_opts.play_effects) {
		if (vamb_on[type]) {
			Mix_FadeOutChannel(ch, 900);
			vamb_on[type] = 0;
		}
		return;
	}
	if (!vamb_chunk[type]) {
		vamb_chunk[type] = Mix_LoadWAV(
			vulture_make_filename(V_SOUND_DIRECTORY, "", vamb_file[type]).c_str());
		if (!vamb_chunk[type])
			return;
		Mix_VolumeChunk(vamb_chunk[type], vamb_vol[type]);
	}
	vsnd_dir(dx, dy, &ang, &dist);
	{
		bool fresh = !vamb_on[type] || !Mix_Playing(ch);

		if (fresh) {
			Mix_FadeInChannel(ch, vamb_chunk[type], -1, 900);
			vamb_on[type] = 1;
		}
		/* s256: the room hears it too - from where it is (out of sight muffled);
		   the wind little; your own heartbeat not at all */
		if (type == 5)
			vac_attach(ch, 0.0f, 1.0f, 0.0f, fresh);
		else if (type == 4)
			vac_attach(ch, 0.0f, 1.0f, 0.25f * vamb_vol[type] / 128.0f, fresh);
		else
			vac_attach_at(ch, dx, dy, vamb_vol[type] / 128.0f, fresh);
	}
	Mix_SetPosition(ch, ang, dist);
}

/* s89: the hero has died for good - fade the music and the environmental
 * loops out and keep them off (no zone changes, no random ambient track,
 * no funeral music on the tombstone screen). */
extern "C" void vulture_music_silence(void)
{
	int ch;

	vmz_silenced = 1;
	if (!vulture_sound_inited)
		return;
	Mix_FadeOutMusic(1200);
	for (ch = 1; ch <= 6; ch++)
		Mix_FadeOutChannel(ch, 1200);
}

/* s91: a positioned one-shot at a given volume (0-128) */
extern "C" void vulture_sfx_at_vol(const char *name, int dx, int dy, int vol)
{
	vsnd_vol_pending = vol;
	vulture_sfx_at(name, dx, dy);
	vsnd_vol_pending = -1;
}

/* s96: the hero's pain - Piper-voiced grunts (hurt_m1-4 / hurt_f1-4).
 * severity 0 small (grunts only sometimes), 1 normal, 2 big (louder).
 * A short cooldown keeps a flurry of hits from stacking grunts. */
extern "C" void vulture_hurt_vocal(int female, int severity)
{
	static Uint32 last = 0;
	Uint32 now = SDL_GetTicks();
	char name[16];

	if (!vulture_sound_inited || !vulture_opts.play_effects)
		return;
	if (now - last < 450)
		return;
	if (severity <= 0 && rand() % 10 >= 4)
		return;
	last = now;
	snprintf(name, sizeof name, "hurt_%c%d", female ? 'f' : 'm', 1 + rand() % 4);
	vsnd_vol_pending = severity >= 2 ? MIX_MAX_VOLUME : severity == 1 ? 100 : 75;
	vulture_sfx(name);
	vsnd_vol_pending = -1;
}

/* s97: the impact of a hit you take, layered by severity:
 * 0 light smack, 1 solid thud, 2 bone-crunch, 3 crunch + deep slam */
extern "C" void vulture_impact(int severity)
{
	if (!vulture_sound_inited || !vulture_opts.play_effects)
		return;
	switch (severity) {
	case 0:
		vulture_sfx("impact_light");
		break;
	case 1:
		vulture_sfx("impact_mid");
		break;
	case 2:
		vulture_sfx("impact_heavy");
		break;
	default:
		vulture_sfx("impact_heavy");
		vulture_sfx("impact_slam");
		break;
	}
}
