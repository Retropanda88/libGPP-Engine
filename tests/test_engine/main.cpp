#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <SDL/SDL.h>
#include <engine/engine.h>
#include <engine/surface_tools.h>
#include <filesystem/fs.h>

const int w = 640;
const int h = 480;

static int done = 0;
static int volume = 128;

const int FPS = 60;
static const Uint32 STARTUP_GRACE_MS = 600;
static const Uint32 REPEAT_INITIAL_DELAY_MS = 260;
static const Uint32 REPEAT_INTERVAL_MS = 85;

Cmixer mixer;

static bool audioInitialized = false;
static int activeAudioFreq = 0;
static int activeAudioChannels = 0;
static int currentTrackFreq = 0;
static int currentTrackChannels = 0;

enum PlayerState
{
	STATE_STOPPED = 0,
	STATE_PLAYING,
	STATE_PAUSED
};

enum PlayMode
{
	MODE_NORMAL = 0,
	MODE_CONTINUOUS,
	MODE_RANDOM
};

static const int kMp3SampleRates[4][3] = {
	{ 11025, 12000,  8000 }, // MPEG 2.5 (ver = 0)
	{     0,     0,     0 }, // Reservado (ver = 1)
	{ 22050, 24000, 16000 }, // MPEG 2   (ver = 2)
	{ 44100, 48000, 32000 }  // MPEG 1   (ver = 3)
};

static bool equalsIgnoreCase(const char *a, const char *b)
{
	if (!a || !b)
		return false;

	while (*a && *b)
	{
		if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
			return false;
		a++;
		b++;
	}
	return *a == '\0' && *b == '\0';
}

static bool hasExtension(const char *filename, const char *ext)
{
	if (!filename || !ext)
		return false;

	size_t lenName = strlen(filename);
	size_t lenExt = strlen(ext);
	if (lenName < lenExt)
		return false;
	return equalsIgnoreCase(filename + lenName - lenExt, ext);
}

static bool probeWavHeader(const char *filepath, int *outFreq, int *outChannels)
{
	FS_FILE *fp = fs_open(filepath, "rb");
	if (!fp)
		return false;

	u8 riffHdr[12];
	if (fs_read(riffHdr, 1, 12, fp) != 12 ||
		memcmp(riffHdr, "RIFF", 4) != 0 ||
		memcmp(riffHdr + 8, "WAVE", 4) != 0)
	{
		fs_close(fp);
		return false;
	}

	bool found = false;
	while (!found)
	{
		u8 chunkHdr[8];
		if (fs_read(chunkHdr, 1, 8, fp) != 8)
			break;

		u32 chunkSize = (u32)chunkHdr[4] |
						((u32)chunkHdr[5] << 8) |
						((u32)chunkHdr[6] << 16) |
						((u32)chunkHdr[7] << 24);

		if (memcmp(chunkHdr, "fmt ", 4) == 0 && chunkSize >= 8)
		{
			u8 fmtBuf[16];
			size_t toRead = (chunkSize < sizeof(fmtBuf)) ? chunkSize : sizeof(fmtBuf);
			if (fs_read(fmtBuf, 1, toRead, fp) == toRead && toRead >= 8)
			{
				int ch = (int)((u16)fmtBuf[2] | ((u16)fmtBuf[3] << 8));
				int sr = (int)((u32)fmtBuf[4] |
							   ((u32)fmtBuf[5] << 8) |
							   ((u32)fmtBuf[6] << 16) |
							   ((u32)fmtBuf[7] << 24));
				if (sr > 0 && (ch == 1 || ch == 2))
				{
					if (outFreq) *outFreq = sr;
					if (outChannels) *outChannels = ch;
					found = true;
				}
			}
			break;
		}
		else
		{
			fs_seek(fp, (long)chunkSize, SEEK_CUR);
		}
	}

	fs_close(fp);
	return found;
}

static bool probeMp3Header(const char *filepath, int *outFreq, int *outChannels)
{
	FS_FILE *fp = fs_open(filepath, "rb");
	if (!fp)
		return false;

	u8 id3[10];
	if (fs_read(id3, 1, 10, fp) == 10 && memcmp(id3, "ID3", 3) == 0)
	{
		u32 tagSize = ((u32)(id3[6] & 0x7F) << 21) |
					  ((u32)(id3[7] & 0x7F) << 14) |
					  ((u32)(id3[8] & 0x7F) << 7)  |
					  ((u32)(id3[9] & 0x7F));
		fs_seek(fp, (long)(10 + tagSize), SEEK_SET);
	}
	else
	{
		fs_seek(fp, 0, SEEK_SET);
	}

	u8 buf[4096];
	size_t bytesRead = fs_read(buf, 1, sizeof(buf), fp);
	fs_close(fp);

	for (size_t i = 0; i + 3 < bytesRead; i++)
	{
		if (buf[i] == 0xFF && (buf[i + 1] & 0xE0) == 0xE0)
		{
			int ver = (buf[i + 1] >> 3) & 0x03;
			int layer = (buf[i + 1] >> 1) & 0x03;
			int srIdx = (buf[i + 2] >> 2) & 0x03;
			int chMode = (buf[i + 3] >> 6) & 0x03;

			if (ver != 1 && layer != 0 && srIdx < 3)
			{
				int sr = kMp3SampleRates[ver][srIdx];
				int ch = (chMode == 3) ? 1 : 2;
				if (sr > 0)
				{
					if (outFreq) *outFreq = sr;
					if (outChannels) *outChannels = ch;
					return true;
				}
			}
		}
	}

	return false;
}

static void detectTrackFormat(const char *filepath, int *outFreq, int *outChannels)
{
	int freq = 44100;
	int ch = 2;

	if (hasExtension(filepath, ".wav"))
		probeWavHeader(filepath, &freq, &ch);
	else if (hasExtension(filepath, ".mp3"))
		probeMp3Header(filepath, &freq, &ch);

	if (outFreq) *outFreq = freq;
	if (outChannels) *outChannels = ch;
}

static bool prepareAudioForTrack(const char *filepath, int bufferSize)
{
	int trackFreq = 44100;
	int trackCh = 2;
	detectTrackFormat(filepath, &trackFreq, &trackCh);

	currentTrackFreq = trackFreq;
	currentTrackChannels = trackCh;

	bool needsReinit = !audioInitialized ||
					   (activeAudioFreq != trackFreq) ||
					   (activeAudioChannels != trackCh);

	if (needsReinit)
	{
		if (audioInitialized)
		{
			mixer.stopMusic();
		}

		if (!mixer.init(trackFreq, trackCh, bufferSize))
		{
			printf("Aviso: No se pudo reabrir mixer a %d Hz (%d ch), reintentando 44100 Hz\n",
				   trackFreq, trackCh);

			if (!audioInitialized)
			{
				if (!mixer.init(44100, 2, bufferSize))
				{
					audioInitialized = false;
					activeAudioFreq = 0;
					activeAudioChannels = 0;
					return false;
				}
				audioInitialized = true;
				activeAudioFreq = 44100;
				activeAudioChannels = 2;
			}
			else if (activeAudioFreq > 0 && activeAudioChannels > 0)
			{
				mixer.init(activeAudioFreq, activeAudioChannels, bufferSize);
			}
		}
		else
		{
			audioInitialized = true;
			activeAudioFreq = trackFreq;
			activeAudioChannels = trackCh;
		}
	}

	if (audioInitialized)
	{
		mixer.setMusicVolume(volume);
	}

	return audioInitialized;
}

static void formatTruncated(char *outBuf, size_t outSize, const char *src, size_t maxChars)
{
	if (!outBuf || outSize == 0)
		return;
	if (!src)
	{
		outBuf[0] = '\0';
		return;
	}

	if (maxChars >= outSize)
		maxChars = outSize - 1;

	size_t len = strlen(src);
	if (len <= maxChars)
	{
		snprintf(outBuf, outSize, "%s", src);
		return;
	}

	if (maxChars <= 2)
	{
		for (size_t i = 0; i < maxChars; i++)
			outBuf[i] = '.';
		outBuf[maxChars] = '\0';
		return;
	}

	size_t keep = maxChars - 2;
	memcpy(outBuf, src, keep);
	outBuf[keep] = '.';
	outBuf[keep + 1] = '.';
	outBuf[keep + 2] = '\0';
}

static int loadAudioFiles(const char *dirPath, char files[][FS_MAX_NAME], int maxFiles)
{
	FS_DIR dir;
	memset(&dir, 0, sizeof(dir));

	if (fs_opendir(&dir, dirPath) < 0)
	{
		printf("Aviso: No se pudo abrir el directorio '%s'\n", dirPath);
		return 0;
	}

	int count = 0;
	FS_DIRENT entry;
	while (count < maxFiles)
	{
		memset(&entry, 0, sizeof(entry));
		int res = fs_readdir(&dir, &entry);
		if (res != 0)
			break;

		if (entry.name[0] == '\0')
			continue;

		if (strcmp(entry.name, ".") == 0 || strcmp(entry.name, "..") == 0)
			continue;

		if (entry.is_dir == 1)
			continue;

		if (hasExtension(entry.name, ".mp3") || hasExtension(entry.name, ".wav"))
		{
			snprintf(files[count], FS_MAX_NAME, "%s", entry.name);
			count++;
		}
	}

	fs_closedir(&dir);
	return count;
}

static void drawFrameOnLogic(int x, int y, int width, int height, u32 borderOuter, u32 borderInner)
{
	int x2 = x + width - 1;
	int y2 = y + height - 1;

	draw_line(x, y, x2, y, borderOuter);
	draw_line(x, y2, x2, y2, borderOuter);
	draw_line(x, y, x, y2, borderOuter);
	draw_line(x2, y, x2, y2, borderOuter);

	if (width > 6 && height > 6)
	{
		draw_line(x + 2, y + 2, x2 - 2, y + 2, borderInner);
		draw_line(x + 2, y2 - 2, x2 - 2, y2 - 2, borderInner);
		draw_line(x + 2, y + 2, x + 2, y2 - 2, borderInner);
		draw_line(x2 - 2, y + 2, x2 - 2, y2 - 2, borderInner);
	}
}

static void drawScrollbarOnLogic(int trackX, int trackY, int trackW, int trackH,
								 int totalItems, int visibleItems, int startIndex,
								 u32 railColor, u32 thumbColor, u32 borderColor)
{
	if (trackH <= 4 || trackW <= 2)
		return;

	int x2 = trackX + trackW - 1;
	int y2 = trackY + trackH - 1;

	fill_rect(logic, trackX, trackY, trackW, trackH, railColor);
	draw_line(trackX, trackY, x2, trackY, borderColor);
	draw_line(trackX, y2, x2, y2, borderColor);
	draw_line(trackX, trackY, trackX, y2, borderColor);
	draw_line(x2, trackY, x2, y2, borderColor);

	if (totalItems <= 0)
		return;

	int innerY = trackY + 2;
	int innerH = trackH - 4;
	int thumbH = innerH;

	if (totalItems > visibleItems && visibleItems > 0)
	{
		thumbH = (innerH * visibleItems) / totalItems;
		if (thumbH < 14)
			thumbH = 14;
		if (thumbH > innerH)
			thumbH = innerH;
	}

	int maxStart = totalItems - visibleItems;
	int thumbOffset = 0;
	if (maxStart > 0 && innerH > thumbH)
	{
		if (startIndex < 0)
			startIndex = 0;
		if (startIndex > maxStart)
			startIndex = maxStart;
		thumbOffset = ((innerH - thumbH) * startIndex) / maxStart;
	}

	fill_rect(logic, trackX + 2, innerY + thumbOffset, trackW - 4, thumbH, thumbColor);
}

static void playTrackAt(int idx, const char *folder, char files[][FS_MAX_NAME],
						char *outPath, size_t outPathSize,
						int *playingIdx, int *selectedIdx, PlayerState *state,
						PlayMode mode, Uint32 *playedMsAcc, Uint32 *lastTickRef)
{
	snprintf(outPath, outPathSize, "%s/%s", folder, files[idx]);
	if (!prepareAudioForTrack(outPath, 1024))
		return;

	bool loopFlag = (mode == MODE_NORMAL);
	mixer.playMusic(outPath, loopFlag);
	*playingIdx = idx;
	*selectedIdx = idx;
	*state = STATE_PLAYING;
	*playedMsAcc = 0;
	*lastTickRef = SDL_GetTicks();
}

static int pickNextTrackIndex(int currentIdx, int total, PlayMode mode)
{
	if (total <= 0)
		return -1;
	if (total == 1)
		return 0;

	if (mode == MODE_RANDOM)
	{
		int nextIdx = rand() % total;
		if (nextIdx == currentIdx)
		{
			nextIdx = (currentIdx + 1) % total;
		}
		return nextIdx;
	}

	if (currentIdx < 0)
		return 0;
	return (currentIdx + 1) % total;
}

static PlayMode nextPlayMode(PlayMode current)
{
	if (current == MODE_CONTINUOUS)
		return MODE_RANDOM;
	if (current == MODE_RANDOM)
		return MODE_NORMAL;
	return MODE_CONTINUOUS;
}

int main(int argc, char **argv)
{
	(void)argc;
	(void)argv;

	srand((unsigned int)time(NULL));

	Init_Sistem("Retro-HiFi Lab Audio Player");

	if (Set_Video(w, h) < 0)
	{
		printf("error: Video fail\n");
		return 1;
	}

	Input joystick;
	joystick.init();

	const char *musicFolder = "menu/music";
	const int MAX_TRACKS = 128;
	char trackFiles[128][FS_MAX_NAME];
	int trackFreqs[128] = {0};
	int trackChannels[128] = {0};
	int trackCount = loadAudioFiles(musicFolder, trackFiles, MAX_TRACKS);

	for (int i = 0; i < trackCount; i++)
	{
		char fullPath[540];
		snprintf(fullPath, sizeof(fullPath), "%s/%s", musicFolder, trackFiles[i]);
		detectTrackFormat(fullPath, &trackFreqs[i], &trackChannels[i]);
	}

	int initFreq = 44100;
	int initCh = 2;
	if (!mixer.init(initFreq, initCh, 1024))
	{
		printf("error: Audio init fail\n");
		return 1;
	}
	audioInitialized = true;
	activeAudioFreq = initFreq;
	activeAudioChannels = initCh;
	mixer.setMusicVolume(volume);

	GPP_Font font;
	font.setFontType(FONT_15);

	const u32 colBorderOut  = color_rgb(70, 120, 180);
	const u32 colBorderIn   = color_rgb(35, 65, 110);
	const u32 colSelFill    = color_rgb(30, 75, 120);
	const u32 colCyan       = color_rgb(0, 220, 255);
	const u32 colMint       = color_rgb(40, 235, 190);
	const u32 colGreenVfd   = color_rgb(110, 250, 140);
	const u32 colPlaying    = color_rgb(80, 255, 90);
	const u32 colPaused     = color_rgb(255, 210, 90);
	const u32 colStopped    = color_rgb(255, 90, 90);
	const u32 colPink       = color_rgb(255, 70, 150);
	const u32 colBarBg      = color_rgb(15, 30, 52);
	const u32 colScrollRail = color_rgb(16, 28, 46);
	const u32 colHelpBg     = color_rgb(14, 22, 36);
	const u32 colTitleSub   = color_rgb(140, 185, 230);
	const u32 colSectionHdr = color_rgb(150, 175, 205);
	const u32 colTextNormal = color_rgb(225, 230, 238);
	const u32 colTextDim    = color_rgb(150, 168, 192);
	const u32 colAquaSoft   = color_rgb(160, 220, 235);

	SDL_Surface *bgSurface = create_surface(w, h, 0);
	if (bgSurface)
	{
		u32 bgTop = color_rgb(12, 20, 36);
		u32 bgBot = color_rgb(20, 34, 58);
		fill_vertical_gradient(bgSurface, bgTop, bgBot);
	}

	const int topX = 24, topY = 42, topW = 592, topH = 148;
	SDL_Surface *topDisplaySurf = create_surface(topW, topH, 0);
	if (topDisplaySurf)
	{
		u32 topA = color_rgb(10, 28, 46);
		u32 topB = color_rgb(16, 44, 68);
		fill_vertical_gradient(topDisplaySurf, topA, topB);
	}

	const int botX = 24, botY = 202, botW = 592, botH = 236;
	SDL_Surface *botDisplaySurf = create_surface(botW, botH, 0);
	if (botDisplaySurf)
	{
		u32 botA = color_rgb(14, 24, 42);
		u32 botB = color_rgb(20, 34, 56);
		fill_vertical_gradient(botDisplaySurf, botA, botB);
	}

	int selectedIndex = 0;
	int playingIndex = -1;
	PlayerState playerState = STATE_STOPPED;
	PlayMode playMode = MODE_CONTINUOUS;
	char currentTrackPath[540] = {0};

	Uint32 playedMsAcc = 0;
	Uint32 lastTickRef = SDL_GetTicks();

	int prevUp = 0, prevDown = 0, prevLeft = 0, prevRight = 0;
	int prevA = 0, prevB = 0, prevX = 0, prevY = 0, prevStart = 0;
	Uint32 upHoldStart = 0, upLastStep = 0;
	Uint32 downHoldStart = 0, downLastStep = 0;
	int animTick = 0;

	char dirShort[20];
	formatTruncated(dirShort, sizeof(dirShort), musicFolder, 14);

	const char *helpPage1 = "UP/DN: LISTA  |  A: PLAY  |  B: PAUSA  |  X: RESUME";
	const char *helpPage2 = "Y: STOP  |  L/R: VOLUMEN  |  START: CAMBIAR MODO";

	const int maxVisible = 6;
	const int sbW = 12;
	const int sbX = botX + botW - sbW - 10;
	const int sbY = botY + 34;
	const int sbH = botH - 46;
	int rowX = botX + 12;
	int rowAreaW = (sbX - 10) - rowX;
	if (rowAreaW < 100)
		rowAreaW = 100;

	while (!done)
	{
		cls();
		joystick.update();
		animTick++;

		Uint32 nowTicks = SDL_GetTicks();
		if (playerState == STATE_PLAYING)
		{
			playedMsAcc += (nowTicks - lastTickRef);
		}
		lastTickRef = nowTicks;

		int upNow = joystick.isDown(0, BUTTON_UP);
		int downNow = joystick.isDown(0, BUTTON_DOWN);
		int leftNow = joystick.isDown(0, BUTTON_LEFT);
		int rightNow = joystick.isDown(0, BUTTON_RIGHT);
		int aNow = joystick.isDown(0, BUTTON_A);
		int bNow = joystick.isDown(0, BUTTON_B);
		int xNow = joystick.isDown(0, BUTTON_X);
		int yNow = joystick.isDown(0, BUTTON_Y);
		int startNow = joystick.isDown(0, BUTTON_START);

		int pressUp = (upNow && !prevUp);
		int pressDown = (downNow && !prevDown);
		int pressA = (aNow && !prevA);
		int pressB = (bNow && !prevB);
		int pressX = (xNow && !prevX);
		int pressY = (yNow && !prevY);
		int pressStart = (startNow && !prevStart);

		if (pressUp)
		{
			upHoldStart = nowTicks;
			upLastStep = nowTicks;
		}
		else if (!upNow)
		{
			upHoldStart = 0;
		}

		if (pressDown)
		{
			downHoldStart = nowTicks;
			downLastStep = nowTicks;
		}
		else if (!downNow)
		{
			downHoldStart = 0;
		}

		prevUp = upNow;
		prevDown = downNow;
		prevLeft = leftNow;
		prevRight = rightNow;
		prevA = aNow;
		prevB = bNow;
		prevX = xNow;
		prevY = yNow;
		prevStart = startNow;

		if (pressStart)
		{
			playMode = nextPlayMode(playMode);
			if (playingIndex >= 0 && playerState != STATE_STOPPED)
			{
				snprintf(currentTrackPath, sizeof(currentTrackPath), "%s/%s", musicFolder, trackFiles[playingIndex]);
				if (prepareAudioForTrack(currentTrackPath, 1024))
				{
					bool loopFlag = (playMode == MODE_NORMAL);
					mixer.playMusic(currentTrackPath, loopFlag);
					playerState = STATE_PLAYING;
					playedMsAcc = 0;
					lastTickRef = SDL_GetTicks();
				}
			}
		}

		if (leftNow && volume > 0)
		{
			volume -= 2;
			if (volume < 0)
				volume = 0;
			mixer.setMusicVolume(volume);
		}
		if (rightNow && volume < MAX_VOLUME)
		{
			volume += 2;
			if (volume > MAX_VOLUME)
				volume = MAX_VOLUME;
			mixer.setMusicVolume(volume);
		}

		if (trackCount > 0)
		{
			bool stepUp = pressUp;
			if (!stepUp && upNow && upHoldStart > 0 &&
				(nowTicks - upHoldStart) >= REPEAT_INITIAL_DELAY_MS &&
				(nowTicks - upLastStep) >= REPEAT_INTERVAL_MS)
			{
				stepUp = true;
				upLastStep = nowTicks;
			}

			bool stepDown = pressDown;
			if (!stepDown && downNow && downHoldStart > 0 &&
				(nowTicks - downHoldStart) >= REPEAT_INITIAL_DELAY_MS &&
				(nowTicks - downLastStep) >= REPEAT_INTERVAL_MS)
			{
				stepDown = true;
				downLastStep = nowTicks;
			}

			if (stepUp)
			{
				selectedIndex--;
				if (selectedIndex < 0)
					selectedIndex = trackCount - 1;
			}

			if (stepDown)
			{
				selectedIndex++;
				if (selectedIndex >= trackCount)
					selectedIndex = 0;
			}

			if (pressA)
			{
				playTrackAt(selectedIndex, musicFolder, trackFiles,
							currentTrackPath, sizeof(currentTrackPath),
							&playingIndex, &selectedIndex, &playerState,
							playMode, &playedMsAcc, &lastTickRef);
			}
		}

		if (pressB && playerState == STATE_PLAYING)
		{
			mixer.pauseMusic();
			playerState = STATE_PAUSED;
		}

		if (pressX && playerState == STATE_PAUSED)
		{
			mixer.resumeMusic();
			playerState = STATE_PLAYING;
			lastTickRef = SDL_GetTicks();
		}

		if (pressY && playerState != STATE_STOPPED)
		{
			mixer.fadeOutMusic(1200);
			playerState = STATE_STOPPED;
			playingIndex = -1;
			currentTrackFreq = 0;
			currentTrackChannels = 0;
			playedMsAcc = 0;
		}

		if (playerState == STATE_PLAYING && playMode != MODE_NORMAL && trackCount > 0)
		{
			if ((playedMsAcc >= STARTUP_GRACE_MS) && !mixer.isMusicPlaying())
			{
				int nextIdx = pickNextTrackIndex(playingIndex, trackCount, playMode);
				if (nextIdx >= 0)
				{
					playTrackAt(nextIdx, musicFolder, trackFiles,
								currentTrackPath, sizeof(currentTrackPath),
								&playingIndex, &selectedIndex, &playerState,
								playMode, &playedMsAcc, &lastTickRef);
				}
			}
		}

		if (bgSurface)
			draw_surface(bgSurface, 0, 0);

		font.setColor(colCyan);
		font.setSize(16);
		font.printf(logic, 26, 14, "RETRO-HIFI LAB // AUDIO DECK v1.0");

		font.setColor(colTitleSub);
		font.setSize(13);
		font.printf(logic, 470, 16, "DIR: %s", dirShort);

		// --- DISPLAY SUPERIOR ---
		if (topDisplaySurf)
			draw_surface(topDisplaySurf, topX, topY);
		drawFrameOnLogic(topX, topY, topW, topH, colBorderOut, colBorderIn);

		const char *rawPlayingName = (playingIndex >= 0) ? trackFiles[playingIndex] : "--- SIN REPRODUCCION ---";
		char nowPlayingShort[36];
		formatTruncated(nowPlayingShort, sizeof(nowPlayingShort), rawPlayingName, 30);

		const char *formatBadge = "[IDLE]";
		if (playingIndex >= 0)
		{
			formatBadge = hasExtension(rawPlayingName, ".mp3") ? "[MP3 STREAM]" : "[WAV PCM]";
		}

		const char *statusLabel = "STOPPED";
		u32 statusColor = colStopped;
		if (playerState == STATE_PLAYING)
		{
			statusLabel = "PLAYING >>";
			statusColor = colPlaying;
		}
		else if (playerState == STATE_PAUSED)
		{
			statusLabel = "PAUSED  ||";
			statusColor = colPaused;
		}

		const char *modeLabel = "NORMAL";
		u32 modeColor = colTextDim;
		if (playMode == MODE_CONTINUOUS)
		{
			modeLabel = "CONTINUA";
			modeColor = colMint;
		}
		else if (playMode == MODE_RANDOM)
		{
			modeLabel = "ALEATORIA";
			modeColor = colPink;
		}

		font.setColor(statusColor);
		font.setSize(14);
		font.printf(logic, topX + 18, topY + 16, "STATUS: %s", statusLabel);

		font.setColor(modeColor);
		font.setSize(13);
		font.printf(logic, topX + 235, topY + 17, "MODO: %s", modeLabel);

		font.setColor(colCyan);
		font.setSize(14);
		font.printf(logic, topX + 435, topY + 16, "%s", formatBadge);

		font.setColor(colGreenVfd);
		font.setSize(18);
		font.printf(logic, topX + 18, topY + 48, "> %s", nowPlayingShort);

		font.setColor(colAquaSoft);
		font.setSize(13);
		font.printf(logic, topX + 18, topY + 92, "VOL:");
		fill_rect(logic, topX + 68, topY + 92, 120, 12, colBarBg);
		int volBarW = (volume * 116) / MAX_VOLUME;
		if (volBarW > 0)
			fill_rect(logic, topX + 70, topY + 94, volBarW, 8, colMint);
		font.printf(logic, topX + 196, topY + 92, "%3d%%", (volume * 100) / MAX_VOLUME);

		int shownFreq = (playingIndex >= 0 && currentTrackFreq > 0)
							? currentTrackFreq
							: ((trackCount > 0 && selectedIndex >= 0 && selectedIndex < trackCount)
								   ? trackFreqs[selectedIndex]
								   : 0);
		font.setColor(colCyan);
		font.setSize(13);
		if (shownFreq > 0)
			font.printf(logic, topX + 245, topY + 92, "FREQ: %d Hz", shownFreq);
		else
			font.printf(logic, topX + 245, topY + 92, "FREQ: --- Hz");

		int eqStartX = topX + 355;
		int eqBaseY = topY + 132;
		int eqStep = animTick / 3;
		for (int b = 0; b < 14; b++)
		{
			int barH = 4;
			if (playerState == STATE_PLAYING)
			{
				barH = 6 + (((eqStep * 5 + b * 17) % 34));
			}
			else if (playerState == STATE_PAUSED)
			{
				barH = 10 + (b % 4) * 3;
			}
			u32 barColor = (barH > 26) ? colPink : colMint;
			int bx = eqStartX + (b * 14);
			if (bx + 8 < topX + topW - 8)
			{
				fill_rect(logic, bx, eqBaseY - barH, 8, barH, barColor);
			}
		}

		// --- DISPLAY INFERIOR ---
		if (botDisplaySurf)
			draw_surface(botDisplaySurf, botX, botY);
		drawFrameOnLogic(botX, botY, botW, botH, colBorderOut, colBorderIn);

		int startIdx = 0;
		if (trackCount > maxVisible && selectedIndex >= maxVisible)
		{
			startIdx = selectedIndex - maxVisible + 1;
			if (startIdx > trackCount - maxVisible)
				startIdx = trackCount - maxVisible;
		}

		font.setColor(colSectionHdr);
		font.setSize(13);
		font.printf(logic, botX + 18, botY + 14, "-- PISTAS DISPONIBLES (%d) --", trackCount);

		if (trackCount > 0)
		{
			font.setColor(colTextDim);
			font.setSize(12);
			font.printf(logic, botX + 435, botY + 14, "%02d/%02d", selectedIndex + 1, trackCount);
		}

		drawScrollbarOnLogic(sbX, sbY, sbW, sbH, trackCount, maxVisible, startIdx,
							 colScrollRail, colCyan, colBorderOut);

		if (trackCount == 0)
		{
			font.setColor(colPaused);
			font.setSize(15);
			font.printf(logic, botX + 20, botY + 64, "No se encontraron archivos .mp3 o .wav");
		}
		else
		{
			font.setSize(15);
			int selRight = rowX + rowAreaW;

			for (int i = 0; i < maxVisible && (startIdx + i) < trackCount; i++)
			{
				int idx = startIdx + i;
				int rowY = botY + 40 + (i * 30);
				bool isSel = (idx == selectedIndex);
				bool isPlay = (idx == playingIndex);

				if (isSel)
				{
					fill_rect(logic, rowX, rowY - 4, rowAreaW, 24, colSelFill);
					draw_line(rowX, rowY - 4, selRight, rowY - 4, colCyan);
					draw_line(rowX, rowY + 20, selRight, rowY + 20, colCyan);
					font.setColor(colCyan);
				}
				else if (isPlay)
				{
					font.setColor(colPlaying);
				}
				else
				{
					font.setColor(colTextNormal);
				}

				const char *cursor = isSel ? ">>" : "  ";
				const char *playMark = isPlay ? " [ON]" : "";
				size_t maxNameChars = isPlay ? 28 : 33;

				char nameShort[FS_MAX_NAME];
				formatTruncated(nameShort, sizeof(nameShort), trackFiles[idx], maxNameChars);

				font.printf(logic, rowX + 6, rowY, "%s %02d. %s%s", cursor, idx + 1, nameShort, playMark);
			}
		}

		fill_rect(logic, 24, 446, w - 48, 22, colHelpBg);
		drawFrameOnLogic(24, 446, w - 48, 22, colBorderIn, colBorderIn);
		font.setColor(colTextDim);
		font.setSize(13);
		const char *activeHelp = ((animTick / 180) % 2 == 0) ? helpPage1 : helpPage2;
		font.printf(logic, 38, 451, "%s", activeHelp);

		Render();
		Fps_sincronizar(FPS);
	}

	if (bgSurface)
		SDL_FreeSurface(bgSurface);
	if (topDisplaySurf)
		SDL_FreeSurface(topDisplaySurf);
	if (botDisplaySurf)
		SDL_FreeSurface(botDisplaySurf);

	off_video();
	shoutdown_sistem();

	return 0;
}