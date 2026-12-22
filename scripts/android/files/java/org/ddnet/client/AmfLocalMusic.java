package org.ddnet.client;

import android.content.Context;
import android.media.MediaPlayer;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;

import java.io.File;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.Locale;

// All MediaPlayer operations run on the main looper. The native polling thread
// reads only the immutable snapshot published by the main thread.
final class AmfLocalMusic {
	private final Context context;
	private final Handler handler = new Handler(Looper.getMainLooper());
	private final ArrayList<File> tracks = new ArrayList<>();
	private volatile String[] snapshot = new String[0];
	private MediaPlayer player;
	private File current;
	private boolean enabled, prepared, wantPlay;
	private long nextScan, generation;

	AmfLocalMusic(Context context) {
		this.context = context.getApplicationContext();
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
		generation++;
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

	private void navigate(int direction, boolean play) {
		if(tracks.isEmpty()) return;
		int index = tracks.indexOf(current);
		int next = index < 0 ? 0 : (index + direction + tracks.size()) % tracks.size();
		load(tracks.get(next), play);
	}

	private void publish() {
		if(!prepared || player == null || current == null) return;
		try {
			String name = current.getName();
			int dot = name.lastIndexOf('.');
			if(dot > 0) name = name.substring(0, dot);
			snapshot = new String[] {name, Integer.toString(player.getCurrentPosition()),
				Integer.toString(player.getDuration()), player.isPlaying() ? "1" : "0",
				Long.toString(generation)};
		} catch(IllegalStateException ignored) {
			snapshot = new String[0];
		}
	}

	String[] snapshot() { return snapshot; }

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
}
