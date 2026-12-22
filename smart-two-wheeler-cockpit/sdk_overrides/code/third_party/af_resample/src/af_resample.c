#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <inttypes.h>
#include <assert.h>

#include "../af_resample.h"

typedef struct af_resample_s {
	void *w;			/* Current filter weights */
	void **xq;			/* Circular buffers */
	unsigned int xi;		/* Index for circular buffers */
	unsigned int wi;		/* Index for w */
	unsigned int i;			/* Number of new samples to put in x queue */
	unsigned int dn;		/* Down sampling factor */
	unsigned int up;		/* Up sampling factor */
	unsigned long long step;	/* Step size for linear interpolation */
	unsigned long long pt;		/* Pointer remainder for linear interpolation */
	int fir_order;
    
    enum af_sample_fmt fmt;
    int sample_size;
    int channels;
    int in_samplerate;

	int out_samplerate;
} af_resample_t;

#define MAX_ORDER       64
#define M_PI_F		3.14159265358979323846f
#define LP		0x00010000  /* Low pass */
#define HP		0x00020000  /* High pass */
#define BP		0x00040000  /* Band pass */
#define BS		0x00080000  /* Band stop */
#define TYPE_MASK	0x000F0000
#define BIZ_EPSILON	(1E-21f)  /* Max error acceptable */

#define max(a, b)(((a) > (b)) ? (a) : (b))
#define min(a, b)(((a) < (b)) ? (a) : (b))

#define ADDQUE(xi, xq, in)					\
	do {							\
		xq[xi] = xq[(xi) + s->fir_order] = *(in);	\
		xi = ((xi) - 1) & (s->fir_order - 1);		\
	} while (0)

static void fir_short(register int16_t *a, register int16_t *b, register int16_t *c, int order)
{
	int i;

	int N = order - order % 8;
	int t = 0;

	for (i = 0; i < N; i+=8) {
		int t0 = (int)a[i+0] * b[i+0];
		int t1 = (int)a[i+1] * b[i+1];
		int t2 = (int)a[i+2] * b[i+2];
		int t3 = (int)a[i+3] * b[i+3];
		int t4 = (int)a[i+4] * b[i+4];
		int t5 = (int)a[i+5] * b[i+5];
		int t6 = (int)a[i+6] * b[i+6];
		int t7 = (int)a[i+7] * b[i+7];
		t += t0+t1+t2+t3+t4+t5+t6+t7;
	}

	for (; i < order; i++)
		t += (int)a[i] * b[i];

	*c = t >> 16;

	if (*c > 16383)
		*c = 16383;
	else if (*c < -16384)
		*c = -16384;

	*c *= 2;
}

static void fir_float(register float *a, register float *b, register float *c, int order)
{
	int i;
	float f[MAX_ORDER];

	for (i = 0; i < order; i++)
		f[i] = a[i] * b[i];

	*c = 0;
	for (i = 0; i < order; i++)
		*c += f[i];
	*c *= 2;
}

static int64_t av_gcd(int64_t a, int64_t b)
{
	if (b)
		return av_gcd(b, a % b);
	else
		return a;
}

static float besselizero(float x)
{
	float temp;
	float sum = 1.0f;
	float u = 1.0f;
	float halfx = x / 2.0f;
	int n = 1;

	do {
		temp = halfx / (float)n;
		u *= temp * temp;
		sum += u;
		n++;
	} while (u >= BIZ_EPSILON * sum);

	return sum;
}

/**
 * Kaiser
 *
 * n window length
 * w buffer for the window parameters
 * b beta parameter of Kaiser window, Beta >= 1
 *
 * Beta trades the rejection of the low pass filter against the
 * transition width from passband to stop band.  Larger Beta means a
 * slower transition and greater stop band rejection.  See Rabiner and
 * Gold (Theory and Application of DSP) under Kaiser windows for more
 * about Beta.  The following table from Rabiner and Gold gives some
 * feel for the effect of Beta:
 *
 * All ripples in dB, width of transition band = D*N where N = window
 * length
 *
 * BETA	 D	 PB RIP	  SB RIP
 * 2.120	 1.50  +-0.27	   -30
 * 3.384	 2.23	 0.0864	   -40
 * 4.538	 2.93	 0.0274	   -50
 * 5.658	 3.62	 0.00868   -60
 * 6.764	 4.32	 0.00275   -70
 * 7.865	 5.0	 0.000868  -80
 * 8.960	 5.7	 0.000275  -90
 * 10.056	 6.4	 0.000087  -100
 */
void af_window_kaiser(int n, float *w, float b)
{
	float tmp;
	float k1 = 1.0f / besselizero(b);
	int k2 = 1 - (n & 1);
	int end = (n + 1) >> 1;
	int i;

	// Calculate window coefficients
	for (i = 0; i < end; i++) {
		tmp = (float)(2 * i + k2) / ((float)n - 1.0f);
		w[end - (1 & (!k2)) + i] = w[end - 1 - i] =
			k1 * besselizero(b * sqrtf(1.0f - tmp * tmp));
	}
}

/**
 *  Design FIR filter using the Window method
 *
 *  n     filter length must be odd for HP and BS filters
 *  w     buffer for the filter taps (must be n long)
 *  fc    cutoff frequencies (1 for LP and HP, 2 for BP and BS)
 *  0 < fc < 1 where 1 <=> Fs/2
 *  flags window and filter type
 *  opt   beta constant used only when designing using kaiser windows
 *
 *  returns 0 if OK, -1 if fail
 */
static int af_filter_design_fir(unsigned int n, float *w, const float *fc,
				unsigned int flags, float opt)
{
	unsigned int o = n & 1;		       /* Indicator for odd filter length */
	unsigned int end = ((n + 1) >> 1) - o; /* Loop end */
	unsigned int i;			       /* Loop index */

	float k1 = 2.0f * M_PI_F;		   /* 2*pi*fc1 */
	float k2 = 0.5f * (float)(1 - o); /* Constant used if the filter has even length */
	float k3;				   /* 2*pi*fc2 Constant used in BP and BS design */
	float g  = 0.0f;			   /* Gain */
	float t1, t2, t3;			   /* Temporary variables */
	float fc1, fc2;			   /* Cutoff frequencies */

	// Sanity check
	if (!w || (n == 0))
		return -1;


	// Get window coefficients
	af_window_kaiser(n, w, opt);

	if (flags & (LP | HP)) {
		fc1 = *fc;
		// Cutoff frequency must be < 0.5 where 0.5 <=> Fs/2
		fc1 = ((fc1 <= 1.0f) && (fc1 > 0.0f)) ? fc1/2.0f : 0.25f;
		k1 *= fc1;

		if (flags & LP) {	/* Low pass filter */

			// If the filter length is odd, there is one point which is exactly
			// in the middle. The value at this point is 2*fCutoff*sin(x)/x,
			// where x is zero. To make sure nothing strange happens, we set this
			// value separately.
			if (o) {
				w[end] = fc1 * w[end] * 2.0f;
				g = w[end];
			}

			// Create filter
			for (i = 0; i < end; i++) {
				t1 = (float)(i + 1) - k2;
				/* Sinc */
				w[end - i - 1] = w[n - end + i] =
					w[end - i - 1] * sinf(k1 * t1) / (M_PI_F * t1);
				/*  Total gain in filter */
				g += 2.0f * w[end - i - 1];
			}
		} else {		/* High pass filter */
			if (!o)		/* High pass filters must have odd length */
				return -1;
			w[end] = 1.0f - (fc1 * w[end] * 2.0f);
			g = w[end];

			// Create filter
			for (i = 0; i < end; i++) {
				t1 = (float)(i + 1);
				/* Sinc */
				w[end - i - 1] = w[n - end + i] =
					-1.0f * w[end - i - 1] * sinf(k1 * t1) / (M_PI_F * t1);
				/*  Total gain in filter */
				g += ((i & 1) ? (2 * w[end - i - 1]) : (-2 * w[end - i - 1]));
			}
		}
	}

	if (flags & (BP | BS)) {
		fc1 = fc[0];
		fc2 = fc[1];
		// Cutoff frequencies must be < 1.0 where 1.0 <=> Fs/2
		fc1 = ((fc1 <= 1.0f) && (fc1 > 0.0f)) ? fc1 / 2.0f : 0.25f;
		fc2 = ((fc2 <= 1.0f) && (fc2 > 0.0f)) ? fc2 / 2.0f : 0.25f;
		k3  = k1 * fc2;		/* 2*pi*fc2 */
		k1 *= fc1;		/* 2*pi*fc1 */

		if (flags & BP) {	/* Band pass */
			// Calculate center tap
			if (o) {
				g = w[end] * (fc1 + fc2);
				w[end] = (fc2 - fc1) * w[end] * 2.0f;
			}

			// Create filter
			for (i = 0; i < end; i++) {
				t1 = (float)(i + 1) - k2;
				t2 = sinf(k3 * t1) / (M_PI_F * t1); /* Sinc fc2 */
				t3 = sinf(k1 * t1) / (M_PI_F * t1); /* Sinc fc1 */
				g += w[end - i - 1] * (t3 + t2); /* Total gain in filter */
				w[end - i - 1] = w[n - end + i] = w[end - i - 1] * (t2 - t3);
			}
		} else {  /* Band stop */
			if (!o)  /* Band stop filters must have odd length */
				return -1;
			w[end] = 1.0f - (fc2 - fc1) * w[end] * 2.0f;
			g = w[end];

			// Create filter
			for (i = 0; i < end; i++) {
				t1 = (float)(i + 1);
				t2 = sinf(k1 * t1) / (M_PI_F * t1); /* Sinc fc1 */
				t3 = sinf(k3 * t1) / (M_PI_F * t1); /* Sinc fc2 */
				w[end-i-1] = w[n - end + i] = w[end - i - 1] * (t2 - t3);
				g += 2 * w[end - i - 1]; /* Total gain in filter */
			}
		}
	}

	// Normalize gain
	g = 1.0f / g;
	for (i = 0; i < n; i++)
		w[i] *= g;

	return 0;
}

static int af_resample_short(af_resample_t *s, char *in_buf, int in_len,
			     char *out_buf, int out_len)
{
	uint32_t len = 0;
	int sample_size = s->sample_size;
	uint32_t ci = s->channels;	/* Index for channels */
	uint32_t nch = s->channels;	/* Number of channels */
	uint32_t up = s->up;
	uint32_t dn = s->dn;
	uint32_t ns = in_len / sample_size;

	register int16_t *w = s->w;
	register uint32_t wi = 0;
	register uint32_t xi = 0;

	if (s->up > s->dn) {
		uint32_t inc = s->up / s->dn;
		uint32_t level = s->up % s->dn;

		// Index current channel
		while (ci--) {
			// Temporary pointers
			register int16_t *x = s->xq[ci];
			register int16_t *in = ((int16_t *)in_buf) + ci;
			register int16_t *out = ((int16_t *)out_buf) + ci;
			int16_t *end = in + ns;  /* Block loop end */
			wi = s->wi;
			xi = s->xi;

			while (in < end) {
				register uint32_t i = inc;
				if (wi < level)
					i++;

				ADDQUE(xi, x, in);
				in += nch;
				while (i--) {
					// Run the FIR filter
					fir_short(&(x[xi]), (&w[wi * s->fir_order]),
							     out, s->fir_order);
					len++;
					out += nch;
					// Update wi to point at the correct polyphase component
					wi = (wi + dn) % up;
				}
			}

		}
		// Save values that needs to be kept for next time
		s->wi = wi;
		s->xi = xi;

	} else if (s->up < s->dn) {
		uint32_t inc = s->dn / s->up;
		uint32_t level = s->dn % s->up;

		register int32_t i = 0;

		// Index current channel
		while (ci--) {
			// Temporary pointers
			register int16_t *x = s->xq[ci];
			register int16_t *in = ((int16_t *)in_buf) + ci;
			register int16_t *out = ((int16_t *)out_buf) + ci;
			register int16_t *end = in + ns;     /* Block loop end */
			i = s->i;
			wi = s->wi;
			xi = s->xi;

			while (in < end) {
				ADDQUE(xi, x, in);
				in += nch;
				if ((--i) <= 0) {
					// Run the FIR filter
					fir_short(&(x[xi]), (&w[wi * s->fir_order]),
							     out, s->fir_order);
					out += nch;
					len++;

					// Update wi to point at the correct polyphase component
					wi = (wi + dn) % up;

					// Insert i number of new samples in queue
					i = inc;
					if (wi < level)
						i++;
				}
			}
		}

		// Save values that needs to be kept for next time
		s->wi = wi;
		s->xi = xi;
		s->i = i;
	}

	return len * sample_size;
}

static int af_resample_float(af_resample_t *s, float *in_buf, int in_len,
			     char *out_buf, int out_len)
{
	uint32_t len = 0;
	int sample_size = s->sample_size;
	uint32_t ci = s->channels;	/* Index for channels */
	uint32_t nch = s->channels;	/* Number of channels */
	uint32_t up = s->up;
	uint32_t dn = s->dn;
	uint32_t ns = in_len / sample_size;

	register float *w = s->w;
	register uint32_t wi = 0;
	register uint32_t xi = 0;

	if (s->up > s->dn) {
		uint32_t inc = s->up / s->dn;
		uint32_t level = s->up % s->dn;

		// Index current channel
		while (ci--) {
			// Temporary pointers
			register float *x = s->xq[ci];
			register float *in = ((float *)in_buf) + ci;
			register float *out = ((float *)out_buf) + ci;
			float *end = in + ns; /* Block loop end */
			wi = s->wi;
			xi = s->xi;

			while (in < end) {
				register uint32_t i = inc;
				if (wi < level)
					i++;

				ADDQUE(xi, x, in);
				in += nch;
				while (i--) {
					// Run the FIR filter
					fir_float(&(x[xi]), (&w[wi * s->fir_order]), out,
						  s->fir_order);
					len++;
					out += nch;
					// Update wi to point at the correct polyphase component
					wi = (wi + dn) % up;
				}
			}
		}
		// Save values that needs to be kept for next time
		s->wi = wi;
		s->xi = xi;

	} else if (s->up < s->dn) {
		uint32_t inc = s->dn / s->up;
		uint32_t level = s->dn % s->up;

		register int32_t i = 0;

		// Index current channel
		while (ci--) {
			// Temporary pointers
			register float *x = s->xq[ci];
			register float *in = ((float *)in_buf) + ci;
			register float *out = ((float *)out_buf) + ci;
			register float *end = in + ns; /* Block loop end */
			i = s->i;
			wi = s->wi;
			xi = s->xi;

			while (in < end) {
				ADDQUE(xi, x, in);
				in += nch;
				if ((--i) <= 0) {
					// Run the FIR filter
					fir_float(&(x[xi]), (&w[wi * s->fir_order]), out,
						  s->fir_order);

					out += nch;
					len++;

					// Update wi to point at the correct polyphase component
					wi = (wi + dn) % up;

					// Insert i number of new samples in queue
					i = inc;
					if (wi < level)
						i++;
				}
			}
		}

		// Save values that needs to be kept for next time
		s->wi = wi;
		s->xi = xi;
		s->i = i;
	}

	return len * sample_size;
}

int af_resample(af_resample_t *s, void *in_buf, int in_len, void *out_buf, int out_len)
{
	int len = af_resample_get_out_buf_size(s, in_len);

	if (out_len < len) {
		printf("out_len(%d) < len(%d)\n", out_len, len);
		return -1;
	}

    if (s->in_samplerate == s->out_samplerate) {
        memcpy(out_buf, in_buf, in_len);
        return in_len;
    }

	if (s->fmt == AF_S16LE)
		return af_resample_short(s, in_buf, in_len, out_buf, out_len);
	else
		return af_resample_float(s, in_buf, in_len, out_buf, out_len);
}

int af_resample_get_out_buf_size(af_resample_t *s, int in_len)
{
	int framesize = s->sample_size * s->channels;
	int i_in_nb = in_len / framesize;
	int i_out_nb = (int64_t)i_in_nb * s->out_samplerate / s->in_samplerate;

	if (i_in_nb * s->out_samplerate % s->in_samplerate)
		i_out_nb += 1;

	return i_out_nb * framesize;
}

static inline int fmt_size(enum af_sample_fmt fmt)
{
    switch (fmt) {
    case AF_S16LE:
        return 2;
    case AF_FLOAT:
        return 4;
    default:
        return 0;
    }
}

af_resample_t *af_resample_init(
    enum af_sample_fmt sample_fmt,
    int channels,
    int in_samplerate,
    int out_samplerate,
    int fir_order)
{
	int i, d = 0;
	af_resample_t *s;
	int in_rate = in_samplerate;
	int out_rate = out_samplerate;
	int channel = channels;
	int sample_size = fmt_size(sample_fmt);

    if (sample_size == 0) {
        printf("Don't support this fmt:%d\n", sample_fmt);
        return NULL;
    }

	if (fir_order > MAX_ORDER) {
		printf("maximal support %d order\n", MAX_ORDER);
		return NULL;
	}

	s = calloc(1, sizeof(af_resample_t));
	if (s == NULL)
		return NULL;

    if (fir_order == 0) {
        if (in_rate == 48000 && out_rate == 16000)
            fir_order = 64;
        else if (in_rate == 48000 && out_rate == 44100)
            fir_order = 32;
        else if (in_rate == 44100 && out_rate == 48000)
            fir_order = 64;
        else
            fir_order = 64;
    }

    s->fmt = sample_fmt;
    s->sample_size = sample_size;
    s->in_samplerate = in_samplerate;
    s->channels = channels;
	s->out_samplerate = out_samplerate;

    if (in_samplerate == out_samplerate)
        return s;

	// Calculate up and down sampling factors
	d = av_gcd(out_rate, in_rate);

	// If sloppy resampling is enabled limit the upsampling factor
	if (out_rate / d > 5000) {
		int up = out_rate / 2;
		int dn = in_rate / 2;
		int m = 2;
		while (out_rate / (d * m) > 5000) {
			d = av_gcd(up, dn);
			up /= 2;
			dn /= 2;
			m *= 2;
		}
		d *= m;
	}

	// Create space for circular buffers
	if (fir_order > 0)
		s->fir_order = fir_order;
	else
		s->fir_order = 8;
	s->xq = malloc(channel * sizeof(void *));
	s->xq[0] = calloc(channel, 2 * s->fir_order * sample_size);

	for (i = 1; i < channel; i++)
		s->xq[i] = (uint8_t *)s->xq[i - 1] + 2 * s->fir_order * sample_size;

	s->xi = 0;

    float *w, *wt, fc;
    int j;
    s->up = out_rate / d;
    s->dn = in_rate / d;
    s->wi = 0;
    s->i = 0;

    // Calculate cutoff frequency for filter
    if (in_rate == 48000 && out_rate == 16000)
        fc = 0.3f;
    else
        fc = 1.0f / (float)(max(s->up, s->dn));

    // Allocate space for polyphase filter bank and prototype filter
    w = malloc(sizeof(float) * s->up * s->fir_order);
    s->w = malloc(s->fir_order * s->up * sample_size);

    // Design prototype filter type using Kaiser window with beta = 10
    if ((NULL == w) || (NULL == s->w) ||
        (-1 == af_filter_design_fir(s->up * s->fir_order, w, &fc, LP, 10.0f))) {
        printf("[resample] Unable to design prototype filter.\n");
        return NULL;
    }
    // Copy data from prototype to polyphase filter
    wt = w;
    switch (sample_fmt) {
    case AF_S16LE:
        for (j = 0; j < s->fir_order; j++) {  /* Columns */
            for (i = 0; i < s->up; i++) { /* Rows */
                float t = (float)s->up * 32767.0f * (*wt);
                ((int16_t *)s->w)[i * s->fir_order + j] =
                    (int16_t)((t >= 0.0f) ? (t + 0.5f) : (t - 0.5f));
                wt++;
            }
        }
        break;
    case AF_FLOAT:
        for (j = 0; j < s->fir_order; j++) {  /* Columns */
            for (i = 0; i < s->up; i++) { /* Rows */
                float t = (float)s->up * (*wt);
                ((float *)s->w)[i * s->fir_order + j] = t;
                wt++;
            }
        }
        break;
    }
    free(w);

	return s;
}

void af_resample_uninit(af_resample_t *s)
{
	if (s) {
		if (s->xq) {
			if (s->xq[0])
				free(s->xq[0]);
			free(s->xq);
			s->xq = NULL;
		}
		free(s->xq);
		free(s->w);
		free(s);
	}
}
