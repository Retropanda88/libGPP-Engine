#include <audio/MP3Decoder.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

Sint16 MP3Decoder::madFixedToPcm(mad_fixed_t sample)
{
	sample += (1L << (MAD_F_FRACBITS - 16));

	if (sample >= MAD_F_ONE)
		sample = MAD_F_ONE - 1;
	else if (sample < -MAD_F_ONE)
		sample = -MAD_F_ONE;

	return (Sint16)(sample >> (MAD_F_FRACBITS + 1 - 16));
}

MP3Decoder::MP3Decoder()
{
	file = NULL;
	initialized = false;
	eofReached = false;
	inputSize = 0;

	stash = NULL;
	stashCapacity = 0;
	stashPos = 0;
	stashAvailable = 0;

	memset(inputBuffer, 0, sizeof(inputBuffer));
	memset(&stream, 0, sizeof(stream));
	memset(&frame, 0, sizeof(frame));
	memset(&synth, 0, sizeof(synth));
}

MP3Decoder::~MP3Decoder()
{
	close();
}

bool MP3Decoder::open(FS_FILE *fp)
{
	if (!fp)
		return false;

	close();

	file = fp;
	eofReached = false;
	stashPos = 0;
	stashAvailable = 0;

	memset(inputBuffer, 0, sizeof(inputBuffer));
	int readBytes = fs_read(inputBuffer, 1, MP3_INPUT_BUFFER_SIZE, file);
	inputSize = (readBytes > 0) ? (size_t)readBytes : 0;

	mad_stream_init(&stream);
	mad_frame_init(&frame);
	mad_synth_init(&synth);

	if (inputSize > 0)
	{
		mad_stream_buffer(&stream, inputBuffer, inputSize);
		stream.error = MAD_ERROR_NONE;
	}
	else
	{
		eofReached = true;
	}

	initialized = true;
	return true;
}

bool MP3Decoder::decodeMorePcm()
{
	if (!initialized || !file)
		return false;

	stashPos = 0;
	stashAvailable = 0;

	while (1)
	{
		if (mad_frame_decode(&frame, &stream))
		{
			if (MAD_RECOVERABLE(stream.error))
			{
				continue;
			}
			else if (stream.error == MAD_ERROR_BUFLEN)
			{
				if (eofReached)
					return false;

				size_t remaining = 0;
				if (stream.next_frame && stream.bufend >= stream.next_frame)
				{
					remaining = (size_t)(stream.bufend - stream.next_frame);
					if (remaining > 0)
						memmove(inputBuffer, stream.next_frame, remaining);
				}

				size_t toRead = (remaining < MP3_INPUT_BUFFER_SIZE) ? (MP3_INPUT_BUFFER_SIZE - remaining) : 0;
				int bytesRead = 0;
				if (toRead > 0)
					bytesRead = fs_read(inputBuffer + remaining, 1, (u32)toRead, file);

				if (bytesRead <= 0)
				{
					eofReached = true;
					if (remaining == 0)
						return false;
					bytesRead = 0;
				}

				inputSize = remaining + (size_t)bytesRead;
				mad_stream_buffer(&stream, inputBuffer, inputSize);
				stream.error = MAD_ERROR_NONE;
				continue;
			}
			else
			{
				return false;
			}
		}

		mad_synth_frame(&synth, &frame);

		unsigned int nsamples = synth.pcm.length;
		unsigned int nchannels = synth.pcm.channels;
		int neededBytes = (int)(nsamples * nchannels * sizeof(Sint16));

		if (neededBytes <= 0)
			continue;

		if (stashCapacity < neededBytes)
		{
			u8 *newStash = (u8 *)realloc(stash, (size_t)neededBytes);
			if (!newStash)
				return false;
			stash = newStash;
			stashCapacity = neededBytes;
		}

		Sint16 *outSamples = (Sint16 *)stash;
		for (unsigned int i = 0; i < nsamples; i++)
		{
			Sint16 left = madFixedToPcm(synth.pcm.samples[0][i]);
			Sint16 right = (nchannels == 2) ? madFixedToPcm(synth.pcm.samples[1][i]) : left;

			outSamples[i * nchannels + 0] = left;
			if (nchannels == 2)
				outSamples[i * nchannels + 1] = right;
		}

#if defined(GEKKO)
		unsigned int totalSamples = nsamples * nchannels;
		for (unsigned int i = 0; i < totalSamples; i++)
		{
			uint16_t v = (uint16_t)outSamples[i];
			outSamples[i] = (Sint16)((v >> 8) | (v << 8));
		}
#endif

		stashPos = 0;
		stashAvailable = neededBytes;
		return true;
	}
}

int MP3Decoder::decode(u8 *buffer, int len)
{
	if (!initialized || !buffer || len <= 0)
		return 0;

	int totalWritten = 0;

	while (totalWritten < len)
	{
		if (stashAvailable <= 0)
		{
			if (!decodeMorePcm())
				break;
		}

		int spaceLeft = len - totalWritten;
		int chunk = (stashAvailable < spaceLeft) ? stashAvailable : spaceLeft;

		memcpy(buffer + totalWritten, stash + stashPos, (size_t)chunk);
		stashPos += chunk;
		stashAvailable -= chunk;
		totalWritten += chunk;
	}

	return totalWritten;
}

void MP3Decoder::rewind()
{
	if (!initialized || !file)
		return;

	fs_seek(file, 0, FS_SEEK_SET);

	mad_synth_finish(&synth);
	mad_frame_finish(&frame);
	mad_stream_finish(&stream);

	mad_stream_init(&stream);
	mad_frame_init(&frame);
	mad_synth_init(&synth);

	eofReached = false;
	stashPos = 0;
	stashAvailable = 0;

	memset(inputBuffer, 0, sizeof(inputBuffer));
	int readBytes = fs_read(inputBuffer, 1, MP3_INPUT_BUFFER_SIZE, file);
	inputSize = (readBytes > 0) ? (size_t)readBytes : 0;

	if (inputSize > 0)
	{
		mad_stream_buffer(&stream, inputBuffer, inputSize);
		stream.error = MAD_ERROR_NONE;
	}
	else
	{
		eofReached = true;
	}
}

void MP3Decoder::close()
{
	if (initialized)
	{
		mad_synth_finish(&synth);
		mad_frame_finish(&frame);
		mad_stream_finish(&stream);
		initialized = false;
	}

	if (stash)
	{
		free(stash);
		stash = NULL;
	}
	stashCapacity = 0;
	stashPos = 0;
	stashAvailable = 0;
	inputSize = 0;
	eofReached = false;

	if (file)
	{
		fs_close(file);
		file = NULL;
	}
}