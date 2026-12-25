#include "client.h"
#include "snd_local.h"

typedef struct wavFileData_s {
	qboolean     fileOpen;
	fileHandle_t f;
	char         fileName[MAX_OSPATH];
	uint32_t     dataBytes;

	// Mixed audio is written ahead of the playback clock and remixed in place.
	// Keep a short history of the mix so only finalized samples hit the file.
	short        *history;
	int          historyFrames;
	int          historyMask;
	qboolean     started;
	int          writeTime;
	int          bufferedEnd;
} wavFileData_t;

typedef struct wav_hdr_s {
	uint32_t ChunkID;
	uint32_t ChunkSize;
	uint32_t Format;

	uint32_t Subchunk1ID;
	uint32_t Subchunk1Size;
	uint16_t AudioFormat;
	uint16_t NumChannels;
	uint32_t SampleRate;
	uint32_t ByteRate;
	uint16_t BlockAlign;
	uint16_t BitsPerSample;

	uint32_t Subchunk2ID;
	uint32_t Subchunk2Size;
} wavHeader_t;

static wavFileData_t wavFile;
static wavHeader_t   wavHeader;
static const short   silenceBuffer[PAINTBUFFER_SIZE * 2];

/*
===============
CL_WriteWaveHeader
===============
*/
static qboolean CL_WriteWaveHeader( void )
{
	Com_Memset( &wavHeader, 0, sizeof( wavHeader ) );

	wavHeader.ChunkID       = 0x46464952; // "RIFF"
	wavHeader.ChunkSize     = 0;
	wavHeader.Format        = 0x45564157; // "WAVE"

	wavHeader.Subchunk1ID   = 0x20746d66; // "fmt "
	wavHeader.Subchunk1Size = 16;         // PCM format chunk size
	wavHeader.AudioFormat   = 1;          // WAVE_FORMAT_PCM
	wavHeader.NumChannels   = 2;          // stereo
	wavHeader.SampleRate    = (uint32_t)dma.speed;
	wavHeader.BitsPerSample = 16;

	wavHeader.ByteRate      = wavHeader.SampleRate * wavHeader.NumChannels * ( wavHeader.BitsPerSample / 8 );
	wavHeader.BlockAlign    = wavHeader.NumChannels * ( wavHeader.BitsPerSample / 8 );

	wavHeader.Subchunk2ID   = 0x61746164; // "data"
	wavHeader.Subchunk2Size = 0;

	return FS_Write( &wavHeader, (int)sizeof( wavHeader ), wavFile.f ) == (int)sizeof( wavHeader );
}

/*
===============
CL_WriteWavePCM
===============
*/
static qboolean CL_WriteWavePCM( const short *samples, int frames )
{
	int bytes;

	if ( frames <= 0 ) {
		return qtrue;
	}

	bytes = frames * 4;

	// WAV uses 32-bit RIFF/data sizes; stop before they overflow.
	if ( wavFile.dataBytes > 0xFFFFFFFFu - 36u - (uint32_t)bytes ) {
		Com_Printf( S_COLOR_WARNING "WAV recording stopped: file size limit reached\n" );
		return qfalse;
	}

	if ( FS_Write( samples, bytes, wavFile.f ) != bytes ) {
		Com_Printf( S_COLOR_WARNING "WAV recording stopped: failed to write %s\n", wavFile.fileName );
		return qfalse;
	}

	wavFile.dataBytes += (uint32_t)bytes;
	return qtrue;
}

/*
===============
CL_FlushWaveHistory

Writes mixed samples up to the sound clock. If the clock outran the history
(e.g. a long stall), pad the missing span with silence.
===============
*/
static qboolean CL_FlushWaveHistory( int limit )
{
	int end;

	if ( !wavFile.started || limit <= wavFile.writeTime ) {
		return qtrue;
	}

	if ( wavFile.bufferedEnd > wavFile.writeTime ) {
		end = ( limit < wavFile.bufferedEnd ) ? limit : wavFile.bufferedEnd;

		while ( wavFile.writeTime < end ) {
			int pos = wavFile.writeTime & wavFile.historyMask;
			int frames = end - wavFile.writeTime;

			if ( frames > wavFile.historyFrames - pos ) {
				frames = wavFile.historyFrames - pos;
			}

			if ( !CL_WriteWavePCM( wavFile.history + pos * 2, frames ) ) {
				return qfalse;
			}

			wavFile.writeTime += frames;
		}
	}

	while ( wavFile.writeTime < limit ) {
		int frames = limit - wavFile.writeTime;
		if ( frames > PAINTBUFFER_SIZE ) {
			frames = PAINTBUFFER_SIZE;
		}

		if ( !CL_WriteWavePCM( silenceBuffer, frames ) ) {
			return qfalse;
		}

		wavFile.writeTime += frames;
	}

	if ( wavFile.bufferedEnd < wavFile.writeTime ) {
		wavFile.bufferedEnd = wavFile.writeTime;
	}

	return qtrue;
}

/*
===============
CL_StoreWaveSamples
===============
*/
static void CL_StoreWaveSamples( const portable_samplepair_t *samples, int startSample, int count )
{
	int i;
	int pos;

	if ( startSample > wavFile.bufferedEnd ) {
		int gap = startSample - wavFile.bufferedEnd;

		if ( gap > wavFile.historyFrames ) {
			// Sample clock jumped too far; resync the history window.
			wavFile.writeTime = startSample;
			wavFile.bufferedEnd = startSample;
		} else {
			for ( i = 0; i < gap; i++ ) {
				pos = ( wavFile.bufferedEnd + i ) & wavFile.historyMask;
				wavFile.history[pos * 2] = 0;
				wavFile.history[pos * 2 + 1] = 0;
			}
			wavFile.bufferedEnd = startSample;
		}
	}

	for ( i = 0; i < count; i++ ) {
		int left  = samples[i].left >> 8;
		int right = samples[i].right >> 8;

		if ( left > 32767 ) {
			left = 32767;
		} else if ( left < -32768 ) {
			left = -32768;
		}

		if ( right > 32767 ) {
			right = 32767;
		} else if ( right < -32768 ) {
			right = -32768;
		}

		pos = ( startSample + i ) & wavFile.historyMask;
		wavFile.history[pos * 2]     = (short)left;
		wavFile.history[pos * 2 + 1] = (short)right;
	}

	if ( startSample + count > wavFile.bufferedEnd ) {
		wavFile.bufferedEnd = startSample + count;
	}
}

/*
===============
CL_CloseWaveFile
===============
*/
static void CL_CloseWaveFile( qboolean writeHeader )
{
	if ( !wavFile.fileOpen ) {
		return;
	}

	if ( writeHeader ) {
		wavHeader.ChunkSize = 36u + wavFile.dataBytes;
		wavHeader.Subchunk2Size = wavFile.dataBytes;

		FS_Seek( wavFile.f, 4, FS_SEEK_SET );
		if ( FS_Write( &wavHeader.ChunkSize, 4, wavFile.f ) != 4 ) {
			Com_Printf( S_COLOR_WARNING "WARNING: failed to finalize wav header for %s\n", wavFile.fileName );
		}

		FS_Seek( wavFile.f, 40, FS_SEEK_SET );
		if ( FS_Write( &wavHeader.Subchunk2Size, 4, wavFile.f ) != 4 ) {
			Com_Printf( S_COLOR_WARNING "WARNING: failed to finalize wav header for %s\n", wavFile.fileName );
		}

		Com_Printf( "Stopped recording %s\n", wavFile.fileName );
	}

	FS_FCloseFile( wavFile.f );

	if ( wavFile.history ) {
		Z_Free( wavFile.history );
	}

	Com_Memset( &wavFile, 0, sizeof( wavFile ) );
	wavFile.f = FS_INVALID_HANDLE;

	Cvar_Set( "cl_waverecording", "0" );
	Cvar_Set( "cl_wavefilename", "" );
	Cvar_Set( "cl_waveoffset", "0" );
}

/*
===============
CL_WriteWaveSamples

Stores post-mix 16-bit stereo PCM from the base backend mixer and writes
samples as the sound clock finalizes them.
===============
*/
void CL_WriteWaveSamples( const portable_samplepair_t *samples, int startSample, int count )
{
	if ( !wavFile.fileOpen || !wavFile.history || !samples || count <= 0 ) {
		return;
	}

	if ( !wavFile.started ) {
		wavFile.writeTime = startSample;
		wavFile.bufferedEnd = startSample;
		wavFile.started = qtrue;
	}

	if ( !CL_FlushWaveHistory( s_soundtime ) ) {
		CL_CloseWaveFile( qfalse );
		return;
	}

	CL_StoreWaveSamples( samples, startSample, count );

	Cvar_SetIntegerValue( "cl_waveoffset", FS_FTell( wavFile.f ) );
}

/*
===============
CL_WaveRecording
===============
*/
qboolean CL_WaveRecording( void )
{
	return wavFile.fileOpen;
}

/*
===============
CL_WavRecord_f

wav_record
wav_record [wavname]
===============
*/
void CL_WavRecord_f( void )
{
	char        filename[MAX_OSPATH];
	char        wavName[MAX_QPATH];
	const char  *arg;
	const char  *backend;
	int         i;
	int         len;
	int         maxFrames;
	int         historyFrames;

	if ( Cmd_Argc() > 2 ) {
		Com_Printf( "wav_record [wavname]\n" );
		return;
	}

	if ( CL_WaveRecording() ) {
		Com_Printf( "Already recording a wav file.\n" );
		return;
	}

	if ( !Cvar_VariableIntegerValue( "s_initsound" ) ) {
		Com_Printf( "Sound subsystem disabled.\n" );
		return;
	}

	backend = Cvar_VariableString( "s_backend" );
	if ( !backend || Q_stricmp( backend, "base" ) != 0 || dma.speed <= 0 ) {
		Com_Printf( S_COLOR_YELLOW "WAV recording requires the base (DMA) sound backend.\n" );
		return;
	}

	if ( Cmd_Argc() == 2 ) {
		arg = Cmd_Argv( 1 );
		Q_strncpyz( wavName, arg, sizeof( wavName ) );
		len = (int)strlen( wavName );
		if ( len >= 4 && !Q_stricmpn( wavName + len - 4, ".wav", 4 ) ) {
			Com_sprintf( filename, sizeof( filename ), "wav/%s", wavName );
		} else {
			Com_sprintf( filename, sizeof( filename ), "wav/%s.wav", wavName );
		}
	} else {
		for ( i = 0; i <= 9999; i++ ) {
			Com_sprintf( wavName, sizeof( wavName ), "wav%04d", i );
			Com_sprintf( filename, sizeof( filename ), "wav/%s.wav", wavName );
			if ( !FS_FileExists( filename ) ) {
				break;
			}
		}

		if ( i > 9999 ) {
			Com_Printf( S_COLOR_ERROR "ERROR: no free file names to create wav file\n" );
			return;
		}
	}

	Com_Printf( "recording to %s.\n", filename );

	Com_Memset( &wavFile, 0, sizeof( wavFile ) );
	wavFile.f = FS_FOpenFileWrite( filename );
	if ( wavFile.f == FS_INVALID_HANDLE ) {
		Com_Printf( S_COLOR_ERROR "ERROR: couldn't open %s for writing.\n", filename );
		return;
	}

	Q_strncpyz( wavFile.fileName, filename, sizeof( wavFile.fileName ) );
	wavFile.dataBytes = 0;

	// Enough history for the maximum mix-ahead window plus mix offset.
	maxFrames = dma.fullsamples + (int)( 0.5f * (float)dma.speed ) + dma.submission_chunk + PAINTBUFFER_SIZE;
	historyFrames = 1;
	while ( historyFrames < maxFrames ) {
		historyFrames <<= 1;
	}
	wavFile.history = Z_Malloc( (size_t)historyFrames * 2 * sizeof( short ) );
	wavFile.historyFrames = historyFrames;
	wavFile.historyMask = historyFrames - 1;

	if ( !CL_WriteWaveHeader() ) {
		Com_Printf( S_COLOR_WARNING "WARNING: failed to write header for %s\n", filename );
		FS_FCloseFile( wavFile.f );
		Z_Free( wavFile.history );
		Com_Memset( &wavFile, 0, sizeof( wavFile ) );
		wavFile.f = FS_INVALID_HANDLE;
		return;
	}

	wavFile.fileOpen = qtrue;

	Cvar_Set( "cl_waverecording", "1" );
	Cvar_Set( "cl_wavefilename", wavName );
	Cvar_Set( "cl_waveoffset", "0" );
}

/*
===============
CL_WavStopRecord_f
===============
*/
void CL_WavStopRecord_f( void )
{
	if ( !CL_WaveRecording() ) {
		Com_Printf( "Not recording a wav file\n" );
		return;
	}

	if ( !CL_FlushWaveHistory( s_soundtime ) ) {
		CL_CloseWaveFile( qfalse );
		return;
	}

	CL_CloseWaveFile( qtrue );
}

/*
====================
CL_CompleteWavName
====================
*/
void CL_CompleteWavName( const char *args, int argNum )
{
	if ( argNum == 2 ) {
		Field_CompleteFilename( "wav", ".wav", qtrue, FS_MATCH_EXTERN | FS_MATCH_STICK );
	}
}
