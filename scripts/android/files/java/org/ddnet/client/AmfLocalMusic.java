package org.ddnet.client;

import android.content.Context;
import android.media.MediaMetadataRetriever;
import android.media.MediaPlayer;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.Locale;

// All MediaPlayer operations run on the main looper. The native polling thread
// reads only the immutable snapshot published by the main thread.
final class AmfLocalMusic {
	private final Context context;
	private final Handler handler = new Handler(Looper.getMainLooper());
	private final HandlerThread metadataThread = new HandlerThread("AMF music metadata");
	private final Handler metadataHandler;
	private final ArrayList<File> tracks = new ArrayList<>();
	private volatile String[] snapshot = new String[0];
	private volatile String[] metadata = new String[] {"", "", ""};
	private volatile byte[] artwork;
	private volatile String syncedLyrics = "";
	private volatile boolean metadataReady;
	private MediaPlayer player;
	private File current;
	private boolean enabled, prepared, wantPlay;
	private long nextScan, generation;
	private static final int MAX_ARTWORK_BYTES = 8 * 1024 * 1024;
	private static final int MAX_LYRICS_BYTES = 256 * 1024;

	AmfLocalMusic(Context context) {
		this.context = context.getApplicationContext();
		metadataThread.start();
		metadataHandler = new Handler(metadataThread.getLooper());
	}

	private final Runnable tick = new Runnable() {
		@Override public void run() {
			if(!enabled) return;
			if(SystemClock.elapsedRealtime() >= nextScan) {
				scan();
				nextScan = SystemClock.elapsedRealtime() + 2000;
			}
			publish();
			handler.postDelayed(this, 250);
		}
	};

	private void scan() {
		File root = context.getExternalFilesDir(null);
		if(root == null) {
			clearTracks();
			return;
		}
		File dir = new File(root, "Music");
		if(!dir.isDirectory() && !dir.mkdirs()) {
			clearTracks();
			return;
		}
		File[] files = dir.listFiles((parent, name) -> {
			String lower = name.toLowerCase(Locale.ROOT);
			return lower.endsWith(".mp3") || lower.endsWith(".ogg") ||
				lower.endsWith(".m4a") || lower.endsWith(".wav") || lower.endsWith(".flac");
		});
		if(files == null) {
			clearTracks();
			return;
		}
		Arrays.sort(files, Comparator.comparing(File::getName, String.CASE_INSENSITIVE_ORDER));
		tracks.clear();
		for(File file : files) if(file.isFile()) tracks.add(file);
		if(current != null && !tracks.contains(current)) {
			release();
			current = null;
			wantPlay = false;
			snapshot = new String[0];
		}
		if(current == null && !tracks.isEmpty()) load(tracks.get(0), false);
	}

	private void clearTracks() {
		tracks.clear();
		release();
		current = null;
		wantPlay = false;
		snapshot = new String[0];
	}

	private void release() {
		prepared = false;
		if(player != null) {
			player.release();
			player = null;
		}
	}

	private void load(File file, boolean play) {
		release();
		current = file;
		wantPlay = play;
		long trackGeneration = ++generation;
		String fallbackTitle = displayName(file);
		metadata = new String[] {fallbackTitle, "", ""};
		artwork = null;
		syncedLyrics = "";
		metadataReady = false;
		loadMetadata(file, trackGeneration, fallbackTitle);
		try {
			MediaPlayer p = new MediaPlayer();
			player = p;
			p.setDataSource(file.getAbsolutePath());
			p.setOnPreparedListener(mp -> {
				if(mp != player) return;
				prepared = true;
				if(wantPlay) mp.start();
				publish();
			});
			p.setOnCompletionListener(mp -> {
				if(mp == player) navigate(1, true);
			});
			p.setOnErrorListener((mp, what, extra) -> {
				if(mp == player) {
					Log.w("AMF music", "Playback error " + what + "/" + extra);
					release();
					current = null;
					wantPlay = false;
					snapshot = new String[0];
				}
				return true;
			});
			p.prepareAsync();
		} catch(Exception e) {
			Log.w("AMF music", "Cannot open local track", e);
			release();
			current = null;
			snapshot = new String[0];
		}
	}

	private static String displayName(File file) {
		String name = file.getName();
		int dot = name.lastIndexOf('.');
		return dot > 0 ? name.substring(0, dot) : name;
	}

	private void loadMetadata(File file, long trackGeneration, String fallbackTitle) {
		metadataHandler.removeCallbacksAndMessages(null);
		metadataHandler.post(() -> {
			String title = fallbackTitle;
			String artist = "";
			String album = "";
			byte[] picture = null;
			MediaMetadataRetriever retriever = new MediaMetadataRetriever();
			try {
				retriever.setDataSource(file.getAbsolutePath());
				String value = retriever.extractMetadata(MediaMetadataRetriever.METADATA_KEY_TITLE);
				if(value != null && !value.trim().isEmpty()) title = value.trim();
				value = retriever.extractMetadata(MediaMetadataRetriever.METADATA_KEY_ARTIST);
				if(value != null) artist = value.trim();
				if(artist.isEmpty()) {
					value = retriever.extractMetadata(MediaMetadataRetriever.METADATA_KEY_ALBUMARTIST);
					if(value != null) artist = value.trim();
				}
				value = retriever.extractMetadata(MediaMetadataRetriever.METADATA_KEY_ALBUM);
				if(value != null) album = value.trim();
				picture = retriever.getEmbeddedPicture();
				if(picture != null && picture.length > MAX_ARTWORK_BYTES) picture = null;
			} catch(RuntimeException e) {
				Log.i("AMF music", "Audio metadata unavailable", e);
			} finally {
				try { retriever.release(); } catch(IOException | RuntimeException ignored) {}
			}

			String lyrics = readAdjacentLyrics(file);
			String[] resultMetadata = new String[] {title, artist, album};
			byte[] resultArtwork = picture;
			String resultLyrics = lyrics;
			handler.post(() -> {
				if(current == null || generation != trackGeneration || !current.equals(file)) return;
				metadata = resultMetadata;
				artwork = resultArtwork;
				syncedLyrics = resultLyrics;
				metadataReady = true;
				publish();
			});
		});
	}

	private static String readAdjacentLyrics(File audioFile) {
		String name = audioFile.getName();
		int dot = name.lastIndexOf('.');
		String base = dot > 0 ? name.substring(0, dot) : name;
		File parent = audioFile.getParentFile();
		if(parent == null) return "";
		File lyricsFile = new File(parent, base + ".lrc");
		if(!lyricsFile.isFile()) {
			File[] siblings = parent.listFiles();
			if(siblings == null) return "";
			String expected = (base + ".lrc").toLowerCase(Locale.ROOT);
			lyricsFile = null;
			for(File sibling : siblings) {
				if(sibling.isFile() && sibling.getName().toLowerCase(Locale.ROOT).equals(expected)) {
					lyricsFile = sibling;
					break;
				}
			}
			if(lyricsFile == null) return "";
		}
		if(lyricsFile.length() > MAX_LYRICS_BYTES) return "";
		try(FileInputStream input = new FileInputStream(lyricsFile);
			ByteArrayOutputStream output = new ByteArrayOutputStream()) {
			byte[] buffer = new byte[8192];
			int read;
			while((read = input.read(buffer)) != -1) {
				if(output.size() + read > MAX_LYRICS_BYTES) return "";
				output.write(buffer, 0, read);
			}
			String lyrics = new String(output.toByteArray(), StandardCharsets.UTF_8);
			return lyrics.startsWith("\uFEFF") ? lyrics.substring(1) : lyrics;
		} catch(IOException e) {
			Log.i("AMF music", "Adjacent LRC file unavailable", e);
			return "";
		}
	}

	private void navigate(int direction, boolean play) {
		if(tracks.isEmpty()) return;
		int index = tracks.indexOf(current);
		int next = index < 0 ? 0 : (index + direction + tracks.size()) % tracks.size();
		load(tracks.get(next), play);
	}

	private void publish() {
		if(!prepared || player == null || current == null) return;
		try {
			String[] currentMetadata = metadata;
			snapshot = new String[] {currentMetadata[0], currentMetadata[1], currentMetadata[2],
				Integer.toString(player.getCurrentPosition()), Integer.toString(player.getDuration()),
				player.isPlaying() ? "1" : "0", Long.toString(generation), metadataReady ? "1" : "0"};
		} catch(IllegalStateException ignored) {
			snapshot = new String[0];
		}
	}

	String[] snapshot() { return snapshot; }
	byte[] artwork() { return artwork; }
	String syncedLyrics() { return syncedLyrics; }

	void command(int command, long value) {
		if(command == 0) {
			if(!enabled) {
				enabled = true;
				nextScan = 0;
				handler.post(tick);
			}
			return;
		}
		if(command == 1) {
			close();
			return;
		}
		if(!enabled) return;
		try {
			switch(command) {
			case 2: navigate(-1, wantPlay); break;
			case 3:
				wantPlay = !wantPlay;
				if(prepared && player != null) {
					if(wantPlay) player.start(); else player.pause();
				}
				break;
			case 4: navigate(1, wantPlay); break;
			case 5:
				if(prepared && player != null)
					player.seekTo((int)Math.max(0, Math.min(value, player.getDuration())));
				break;
			}
			publish();
		} catch(IllegalStateException e) {
			Log.w("AMF music", "Playback command failed", e);
		}
	}

	void close() {
		enabled = false;
		handler.removeCallbacks(tick);
		release();
		current = null;
		wantPlay = false;
		snapshot = new String[0];
	}

	void shutdown() {
		close();
		metadataHandler.removeCallbacksAndMessages(null);
		metadataThread.quitSafely();
	}
}
