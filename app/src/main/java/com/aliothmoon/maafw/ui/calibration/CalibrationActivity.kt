package com.aliothmoon.maafw.ui.calibration

import com.aliothmoon.maafw.calibration.CalibrationCapturer
import com.aliothmoon.maafw.calibration.CalibrationStorage
import com.aliothmoon.maafw.calibration.SafeInsetsPx

import android.content.Context
import android.content.Intent
import android.os.Bundle
import android.widget.Toast
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import androidx.lifecycle.lifecycleScope
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.constant.AppFiles
import com.aliothmoon.maafw.constant.AppPaths
import com.aliothmoon.maafw.privileged.PrivilegedServicePort
import com.aliothmoon.maafw.runner.PetitAgentEnv
import com.aliothmoon.maafw.settings.AppSettingsManager
import com.aliothmoon.maafw.theme.MaaFwTheme
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.koin.android.ext.android.inject
import java.io.File

/**
 * 全屏横屏实机校准 Activity：托管冻结画布、SAF 选图与校准包 `.zip` 离线导入/导出。
 */
class CalibrationActivity : ComponentActivity() {

    private val appSettings: AppSettingsManager by inject()
    private val servicePort: PrivilegedServicePort by inject()

    private val frameFilesState = mutableStateOf<List<File>>(emptyList())
    private val reloadProfileToken = mutableIntStateOf(0)

    private val piRoot: File
        get() = File(AppPaths.ROOT, AppFiles.PI_DIR)

    private val pickImageLauncher = registerForActivityResult(
        ActivityResultContracts.OpenDocument(),
    ) { uri ->
        if (uri == null) return@registerForActivityResult
        lifecycleScope.launch {
            val copied = withContext(Dispatchers.IO) {
                runCatching {
                    val out = File(CalibrationCapturer.cacheDir(this@CalibrationActivity), "pick_${System.currentTimeMillis()}.png")
                    contentResolver.openInputStream(uri)?.use { input ->
                        out.outputStream().use { output -> input.copyTo(output) }
                    } ?: error("Cannot open image URI")
                    out
                }
            }
            copied.fold(
                onSuccess = { file ->
                    frameFilesState.value = listOf(file)
                },
                onFailure = { e ->
                    showToast(getString(R.string.cal_msg_error, e.message.orEmpty()))
                },
            )
        }
    }

    private val exportZipLauncher = registerForActivityResult(
        ActivityResultContracts.CreateDocument("application/zip"),
    ) { uri ->
        if (uri == null) return@registerForActivityResult
        lifecycleScope.launch {
            val res = withContext(Dispatchers.IO) {
                runCatching {
                    contentResolver.openOutputStream(uri)?.use { out ->
                        CalibrationStorage.exportCalibrationZip(piRoot, out)
                    } ?: error("Cannot open export URI")
                }
            }
            res.fold(
                onSuccess = { count -> showToast(getString(R.string.cal_msg_exported, count)) },
                onFailure = { e -> showToast(getString(R.string.cal_msg_error, e.message.orEmpty())) },
            )
        }
    }

    private val importZipLauncher = registerForActivityResult(
        ActivityResultContracts.OpenDocument(),
    ) { uri ->
        if (uri == null) return@registerForActivityResult
        lifecycleScope.launch {
            val res = withContext(Dispatchers.IO) {
                runCatching {
                    contentResolver.openInputStream(uri)?.use { input ->
                        CalibrationStorage.importCalibrationZip(piRoot, input)
                    } ?: error("Cannot open import URI")
                }
            }
            res.fold(
                onSuccess = { count ->
                    reloadProfileToken.intValue += 1
                    showToast(getString(R.string.cal_msg_imported, count))
                },
                onFailure = { e -> showToast(getString(R.string.cal_msg_error, e.message.orEmpty())) },
            )
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        hideSystemBars()

        val passedPaths = intent.getStringArrayListExtra(EXTRA_FRAME_PATHS)
            ?.map(::File)
            ?.filter { it.isFile }
            .orEmpty()
        frameFilesState.value = passedPaths.ifEmpty { CalibrationCapturer.listCachedFrames(this) }

        val rawInsets = PetitAgentEnv.readForegroundSafeInsets(this)
        val detectedInsets = SafeInsetsPx(rawInsets.left, rawInsets.top, rawInsets.right, rawInsets.bottom)

        setContent {
            val themeStyle by appSettings.themeStyle.collectAsState()
            MaaFwTheme(themeStyle = themeStyle) {
                CalibrationScreen(
                    piRoot = piRoot,
                    initialFrames = frameFilesState.value,
                    detectedInsets = detectedInsets,
                    onCapture = { mode, onTick ->
                        CalibrationCapturer.capture(
                            context = this@CalibrationActivity,
                            mode = mode,
                            backend = appSettings.startupBackend.value,
                            servicePort = servicePort,
                            onCountdownTick = onTick,
                        )
                    },
                    onPickImage = { pickImageLauncher.launch(arrayOf("image/png", "image/jpeg", "image/webp")) },
                    onExportZip = { exportZipLauncher.launch("petitmeow-calibration.zip") },
                    onImportZip = { importZipLauncher.launch(arrayOf("application/zip", "application/octet-stream")) },
                    onMessage = ::showToast,
                    onClose = ::finish,
                    reloadProfileToken = reloadProfileToken.intValue,
                )
            }
        }
    }

    private fun hideSystemBars() {
        WindowCompat.setDecorFitsSystemWindows(window, false)
        val controller = WindowInsetsControllerCompat(window, window.decorView)
        controller.systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        controller.hide(WindowInsetsCompat.Type.systemBars())
    }

    private fun showToast(text: String) {
        Toast.makeText(this, text, Toast.LENGTH_SHORT).show()
    }

    companion object {
        private const val EXTRA_FRAME_PATHS = "frame_paths"

        fun launch(context: Context, frameFiles: List<File> = emptyList()) {
            val intent = Intent(context, CalibrationActivity::class.java).apply {
                addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                if (frameFiles.isNotEmpty()) {
                    putStringArrayListExtra(EXTRA_FRAME_PATHS, ArrayList(frameFiles.map { it.absolutePath }))
                }
            }
            context.startActivity(intent)
        }
    }
}
