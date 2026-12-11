#ifndef MP3DECODER_H_
#define MP3DECODER_H_

#include <stddef.h>
#include <SDL/SDL.h>
#include <engine/types.h>
#include <audio/IAudioDecoder.h>
#include <filesystem/fs.h>
#include <audio/libmad/mad.h>

#ifndef MP3_INPUT_BUFFER_SIZE
#define MP3_INPUT_BUFFER_SIZE 8192
#endif

#ifndef MAD_BUFFER_GUARD
#define MAD_BUFFER_GUARD 8
#endif

class MP3Decoder : public IAudioDecoder
{
  public:
	MP3Decoder();
	virtual ~MP3Decoder();

	virtual bool open(FS_FILE *file);
	virtual int decode(u8 *buffer, int len);
	virtual void rewind();
	virtual void close();

  private:
	bool decodeMorePcm();
	static Sint16 madFixedToPcm(mad_fixed_t sample);

	FS_FILE *file;
	bool initialized;
	bool eofReached;

	unsigned char inputBuffer[MP3_INPUT_BUFFER_SIZE + MAD_BUFFER_GUARD];
	size_t inputSize;

	struct mad_stream stream;
	struct mad_frame frame;
	struct mad_synth synth;

	u8 *stash;
	int stashCapacity;
	int stashPos;
	int stashAvailable;
};

#endif /* MP3DECODER_H_ */
