package stsync.android.ui

import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.lifecycle.ViewModel
import androidx.lifecycle.viewModelScope
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import stsync.android.SetupSafSelection

// Activity-owned work survives tab changes and configuration recreation. Process
// death still uses the setup manager's durable interruption/recovery records.
class TavernOperationModel : ViewModel() {
    val scope: CoroutineScope get() = viewModelScope
    var busy by mutableStateOf(false)
    var notice by mutableStateOf("")
    var activeTaskId by mutableStateOf("")
    var recoveryChecked by mutableStateOf(false)
    var recoveryChecking by mutableStateOf(false)
    internal var recoveryGeneration = 0L
    var recoveryError by mutableStateOf("")
    internal var safSelection by mutableStateOf(SetupSafSelection())
    internal var safScanJob: Job? = null
}
