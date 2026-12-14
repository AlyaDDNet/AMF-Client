package org.ddnet.client;

import android.app.NativeActivity;
import android.content.*;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.Signature;
import android.content.pm.ActivityInfo;
import android.net.Uri;
import android.os.*;
import android.provider.Settings;
import android.system.Os;
import android.widget.Toast;

import androidx.core.content.FileProvider;

import androidx.core.content.ContextCompat;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.security.MessageDigest;
import java.util.Arrays;
import java.util.Enumeration;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

import org.libsdl.app.SDLActivity;

public class ClientActivity extends SDLActivity {

	private static final int COMMAND_RESTART_APP = SDLActivity.COMMAND_USER + 1;
	private static final int REQUEST_INSTALL_APK = 7193;
	private static final int REQUEST_INSTALL_PERMISSION = 7194;

	private String[] launchArguments = new String[0];
	private String pendingUpdateApk = null;

	private final Object serverServiceMonitor = new Object();
	private Messenger serverServiceMessenger = null;
	private final ServiceConnection serverServiceConnection = new ServiceConnection() {
		@Override
		public void onServiceConnected(ComponentName name, IBinder service) {
			synchronized(serverServiceMonitor) {
				serverServiceMessenger = new Messenger(service);
			}
		}

		@Override
		public void onServiceDisconnected(ComponentName name) {
			synchronized(serverServiceMonitor) {
				serverServiceMessenger = null;
			}
		}
	};

	@Override
	protected String[] getLibraries() {
		return new String[] {
			"DDNet",
		};
	}

	@Override
	public void onCreate(Bundle savedInstanceState) {
		setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE);

		Intent intent = getIntent();
		if(intent != null) {
			String gfxBackend = intent.getStringExtra("gfx-backend");
			if(gfxBackend != null) {
				if(gfxBackend.equals("Vulkan")) {
					launchArguments = new String[] {"gfx_backend Vulkan"};
				} else if(gfxBackend.equals("GLES")) {
					launchArguments = new String[] {"gfx_backend GLES"};
				}
			}
		}

		super.onCreate(savedInstanceState);
	}

	@Override
	protected void onDestroy() {
		super.onDestroy();
		synchronized(serverServiceMonitor) {
			if(serverServiceMessenger != null) {
				unbindService(serverServiceConnection);
			}
		}
	}

	@Override
	protected void onResume() {
		super.onResume();
		if(pendingUpdateApk != null) {
			String apkPath = pendingUpdateApk;
			pendingUpdateApk = null;
			if(Build.VERSION.SDK_INT < 26 || getPackageManager().canRequestPackageInstalls()) {
				beginVerifiedUpdateInstall(apkPath);
			} else {
				Toast.makeText(this, "Allow AMF Client to install updates in Android settings, then retry.", Toast.LENGTH_LONG).show();
			}
		}
	}

	@Override
	protected String[] getArguments() {
		return launchArguments;
	}

	@Override
	protected boolean onUnhandledMessage(int command, Object param) {
		switch(command) {
		case COMMAND_RESTART_APP:
			restartApp();
			return true;
		}
		return false;
	}

	private void restartApp() {
		Intent restartIntent =
			Intent.makeRestartActivityTask(
				getPackageManager().getLaunchIntentForPackage(
					getPackageName()
				).getComponent()
			);
		restartIntent.setPackage(getPackageName());
		startActivity(restartIntent);
	}

	// Called from native CUpdater only after the HTTPS download passed SHA-256.
	// Android assets may be a direct APK or a ZIP containing exactly one APK.
	// The extracted package is independently checked before the system installer.
	public boolean requestVerifiedUpdateInstall(String archivePath) {
		if(archivePath == null || archivePath.isEmpty()) {
			return false;
		}
		runOnUiThread(() -> beginVerifiedUpdateInstall(archivePath));
		return true;
	}

	private void beginVerifiedUpdateInstall(String archivePath) {
		try {
			File archive = new File(archivePath).getCanonicalFile();
			File externalRoot = getExternalFilesDir(null);
			File updateDirectory = externalRoot == null ? null : new File(externalRoot, "user/update").getCanonicalFile();
			if(updateDirectory == null || !updateDirectory.equals(archive.getParentFile()) || !archive.isFile() || archive.length() <= 0) {
				throw new SecurityException("Update file is outside the private AMF update directory.");
			}
			File apk;
			if("amfclient-release.apk".equals(archive.getName())) {
				apk = archive;
			} else if("amfclient-release.zip".equals(archive.getName())) {
				apk = extractSingleUpdateApk(archive, updateDirectory);
			} else {
				throw new SecurityException("Update archive has an unexpected name.");
			}

			PackageManager pm = getPackageManager();
			int flags = Build.VERSION.SDK_INT >= 28 ? PackageManager.GET_SIGNING_CERTIFICATES : PackageManager.GET_SIGNATURES;
			PackageInfo installed = pm.getPackageInfo(getPackageName(), flags);
			PackageInfo candidate = pm.getPackageArchiveInfo(apk.getAbsolutePath(), flags);
			if(candidate == null || candidate.applicationInfo == null || !getPackageName().equals(candidate.packageName)) {
				throw new SecurityException("Update APK has an unexpected application id.");
			}
			candidate.applicationInfo.sourceDir = apk.getAbsolutePath();
			candidate.applicationInfo.publicSourceDir = apk.getAbsolutePath();
			long installedVersion = Build.VERSION.SDK_INT >= 28 ? installed.getLongVersionCode() : installed.versionCode;
			long candidateVersion = Build.VERSION.SDK_INT >= 28 ? candidate.getLongVersionCode() : candidate.versionCode;
			if(candidateVersion <= installedVersion) {
				throw new SecurityException("Update APK version is not newer than the installed version.");
			}
			if(!Arrays.equals(signerFingerprints(installed), signerFingerprints(candidate))) {
				throw new SecurityException("Update APK signing certificate does not match the installed app.");
			}

			if(Build.VERSION.SDK_INT >= 26 && !pm.canRequestPackageInstalls()) {
				pendingUpdateApk = apk.getAbsolutePath();
				Intent settings = new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
					Uri.parse("package:" + getPackageName()));
				startActivityForResult(settings, REQUEST_INSTALL_PERMISSION);
				return;
			}

			Uri contentUri = FileProvider.getUriForFile(this, getPackageName() + ".updateprovider", apk);
			Intent installer = new Intent(Intent.ACTION_VIEW);
			installer.setDataAndType(contentUri, "application/vnd.android.package-archive");
			installer.setClipData(ClipData.newRawUri("AMF Client update", contentUri));
			installer.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
			startActivityForResult(installer, REQUEST_INSTALL_APK);
		} catch(Exception e) {
			Toast.makeText(this, "AMF Client could not validate or open the update. Retry or install it manually.", Toast.LENGTH_LONG).show();
		}
	}

	private static File extractSingleUpdateApk(File archive, File directory) throws Exception {
		final long MAX_APK_BYTES = 512L * 1024L * 1024L;
		final int MAX_ENTRIES = 100000;
		ZipEntry apkEntry = null;
		try(ZipFile zip = new ZipFile(archive)) {
			Enumeration<? extends ZipEntry> entries = zip.entries();
			int entryCount = 0;
			while(entries.hasMoreElements()) {
				if(++entryCount > MAX_ENTRIES)
					throw new SecurityException("Update archive contains too many entries.");
				ZipEntry entry = entries.nextElement();
				String name = entry.getName();
				if(name.startsWith("/") || name.indexOf('\\') >= 0 || name.matches("^[A-Za-z]:.*"))
					throw new SecurityException("Unsafe update archive path.");
				for(String segment : name.split("/")) {
					if("..".equals(segment))
						throw new SecurityException("Unsafe update archive path.");
				}
				if(!entry.isDirectory() && name.toLowerCase(java.util.Locale.ROOT).endsWith(".apk")) {
					if(apkEntry != null)
						throw new SecurityException("Update archive contains multiple APK files.");
					apkEntry = entry;
				}
			}
			if(apkEntry == null || apkEntry.getSize() <= 0 || apkEntry.getSize() > MAX_APK_BYTES)
				throw new SecurityException("Update archive does not contain a valid sized APK.");

			File temporary = File.createTempFile("amf-update-", ".apk.tmp", directory).getCanonicalFile();
			if(!directory.equals(temporary.getParentFile())) {
				temporary.delete();
				throw new SecurityException("Unsafe update temporary path.");
			}
			long written = 0;
			try {
				try(InputStream input = zip.getInputStream(apkEntry); FileOutputStream output = new FileOutputStream(temporary, false)) {
					byte[] buffer = new byte[64 * 1024];
					int count;
					while((count = input.read(buffer)) != -1) {
						written += count;
						if(written > MAX_APK_BYTES)
							throw new SecurityException("Expanded update APK exceeds the size limit.");
						output.write(buffer, 0, count);
					}
					output.getFD().sync();
				}
			} catch(Exception e) {
				temporary.delete();
				throw e;
			}
			if(written != apkEntry.getSize()) {
				temporary.delete();
				throw new SecurityException("Update APK size does not match its archive entry.");
			}
			File result = new File(directory, "amfclient-release.apk").getCanonicalFile();
			if(!directory.equals(result.getParentFile())) {
				temporary.delete();
				throw new SecurityException("Unsafe update destination.");
			}
			try {
				Os.rename(temporary.getAbsolutePath(), result.getAbsolutePath());
			} catch(Exception e) {
				temporary.delete();
				throw e;
			}
			return result;
		}
	}

	private static String[] signerFingerprints(PackageInfo info) throws Exception {
		Signature[] signers;
		if(Build.VERSION.SDK_INT >= 28 && info.signingInfo != null) {
			signers = info.signingInfo.getApkContentsSigners();
		} else {
			signers = info.signatures;
		}
		if(signers == null || signers.length == 0) {
			throw new SecurityException("APK signing certificate is missing.");
		}
		String[] fingerprints = new String[signers.length];
		MessageDigest digest = MessageDigest.getInstance("SHA-256");
		for(int i = 0; i < signers.length; i++) {
			byte[] bytes = digest.digest(signers[i].toByteArray());
			StringBuilder hex = new StringBuilder(bytes.length * 2);
			for(byte value : bytes) {
				hex.append(String.format(java.util.Locale.ROOT, "%02x", value & 0xff));
			}
			fingerprints[i] = hex.toString();
		}
		Arrays.sort(fingerprints);
		return fingerprints;
	}

	// Called from native code, see android_main.cpp
	public void startServer(String[] arguments) {
		synchronized(serverServiceMonitor) {
			if(serverServiceMessenger != null) {
				return;
			}
			Intent startIntent = ServerService.createStartIntent(this, arguments);
			ContextCompat.startForegroundService(this, startIntent);
			bindService(startIntent, serverServiceConnection, 0);
		}
	}

	// Called from native code, see android_main.cpp
	public void executeCommand(String command) {
		synchronized(serverServiceMonitor) {
			if(serverServiceMessenger == null) {
				return;
			}
			try {
				serverServiceMessenger.send(ServerService.createExecuteCommandMessage(command));
			} catch (RemoteException e) {
				// Connection broken
				unbindService(serverServiceConnection);
			}
		}
	}

	// Called from native code, see android_main.cpp
	public boolean isServerRunning() {
		synchronized(serverServiceMonitor) {
			return serverServiceMessenger != null;
		}
	}
}
