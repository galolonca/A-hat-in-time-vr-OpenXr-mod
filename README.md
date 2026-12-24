# HatInTimeVR — OpenXR VR Mod for *A Hat in Time*

Нативный C++ OpenXR VR-мод для **A Hat in Time** (`HatinTimeGame.exe` build `12097`, 64-bit) / Native C++ OpenXR VR mod for **A Hat in Time** (`HatinTimeGame.exe` build `12097`, 64-bit).

Реализован в виде прокси-библиотеки `d3d9.dll` с мостом **D3D9On12 → D3D12 → OpenXR** без копирования кадров через CPU (`zero-CPU-readback`). Оригинальные файлы игры и `HatinTimeSystemSettings.ini` не изменяются.

> [Русский](#русский) | [English](#english)

---

## Русский

### Возможности
- **Режимы 1-го и 3-го лица (стерео 6DoF):** мгновенное переключение на лету (`F12` или `L-Grip + X`). В режиме от 1-го лица выставляется детский рост и масштаб мира (`FirstPersonWorldScale=42.0`), ближняя плоскость отсечения `FirstPersonNearClip=3.0`, отключается пиксельное растворение (dither-прозрачность) модели рядом с камерой и включается ходьба по направлению взгляда (`HeadOrientedMovement=1`). В режиме от 3-го лица автоматически возвращаются штатные анимации игры (`BodyIKInThirdPerson=0`).
- **Полный IK головы, рук и рукавов (6DoF):**
  - Точная привязка 1:1 к контроллерам (`GripPose` для позиции + `AimPose` для ориентации, без завала кисти в сторону триггера).
  - Адаптивная двухкостная IK рук (`MaxArmStretch=2.5`) и естественное положение локтей.
  - Ограничение поворота корпуса (`MaxTorsoYawOffsetDeg=45.0`) с плавным скручиванием верхней части спины.
  - Стабилизация манжет рукавов (`L_SleeveJNT` / `R_SleeveJNT`): отсечён джиггл PhysX, манжеты плавно следуют за направлением ладони без скручивания.
- **Физический ближний бой и жесты:**
  - Зажмите **правый Grip** в режиме от 1-го лица, чтобы достать зонтик/оружие и физически бить врагов и предметы взмахом руки (`GripToAttack=1`, `GripStrikeVelocity=0.65`, `VRPhysicalMelee=1`). Встроенные анимации вращения/рывка при ударе подавляются.
  - Физическое приседание при реальном приседании ниже откалиброванной высоты головы (`PhysicalCrouchEnabled=1`, порог `0.40 м`).
  - Виброотклик (haptics) для ударов, жестов, кликов по меню и переключения режимов.
- **Синхронизация Online Party (25 Гц):** передача позы головы и рук другим игрокам с установленным модом (включая наблюдателей на мониторе без шлема при `SpectatorSyncWithoutHMD=1`). Полная совместимость с обычными игроками без мода — для них пакеты безопасно игнорируются.
- **Универсальная поддержка OpenXR:** работает с **Pico 4** (через Virtual Desktop / VDXR и нативный OpenXR), **Meta Quest** (Link / Air Link / Virtual Desktop), **Valve Index**, **HTC Vive**, **Windows Mixed Reality** и fallback-профилем `KHR Simple`.
- **Чёткая картинка без мыла:** нативное разрешение рендера для каждого глаза из вашего OpenXR-стримера (`MatchOpenXRResolution=1`, например `2112x2112` на VDXR), компактное зеркало на мониторе (`DesktopMirrorMaxHeight=900`) и отключение `MotionBlur`, `DepthOfField`, `TemporalAA` и `OneFrameThreadLag` прямо в памяти.
- **Широкоформатный UI (16:9) и лазерные указки:** 2D-интерфейс выводится на отдельный слой `XrCompositionLayerQuad` с сохранением пропорций `16:9` (без обрезки), поддерживаются стереоскопические 3D-лазеры с курсором и центровка мира/интерфейса по взгляду.

### Требования
- Windows 10 / 11 (64-bit).
- **A Hat in Time** (`HatinTimeGame.exe` build `12097`, 64-bit).
- В настройках графики игры (**Graphics API**) выберите **Default**, **DX9** или **DX12** (НЕ выбирайте **Vulkan**).
- Запущенный OpenXR-рантайм перед стартом игры (например, Virtual Desktop Streamer с выбранным VDXR для Pico 4).

### Установка и удаление
1. Скачайте архив `HatInTimeVR-v1.0.0.zip` из раздела [Releases](https://github.com/galolonca/A-hat-in-time-vr-OpenXr-mod/releases/latest).
2. Распакуйте `d3d9.dll` и `HatInTimeVR.ini` в папку с игрой:
   `...\steamapps\common\HatinTime\Binaries\Win64\`
3. Запустите шлем/OpenXR-рантайм и затем игру.

Для удаления достаточно удалить `d3d9.dll` (и при желании `HatInTimeVR.ini` и `HatInTimeVR.log`) из папки `Binaries\Win64\`.
При сборке из исходников также доступны скрипты `deploy.bat` и `uninstall.bat` (поддерживают автоопределение Steam-папки или явный путь первым аргументом).

### Управление на VR-контроллерах
- **Левый стик:** движение (в 1-м лице — по направлению взгляда)
- **Правый стик:** поворот камеры (плавный или шаговый при `SnapTurnAngle > 0`)
- **Правый Grip (удерживать в 1-м лице):** достать зонтик/оружие и атаковать физическими взмахами
- **Левый Grip + Правый стик:** крестовина (D-Pad)
- **A / B / X / Y:** кнопки геймпада A / B / X / Y
- **Menu:** Start (также временно включает лазер интерфейса)
- **Левый / Правый Trigger:** LT / RT (в режиме лазера — клик ЛКМ по интерфейсу)
- **Левый Grip:** LB (а также RB для правого Grip в режиме от 3-го лица)
- **L3 + R3** или **удержание L-Grip + R-Grip (0.5 с):** центровка мира и HUD по взгляду
- **L-Grip + X:** переключение 1-е лицо / 3-е лицо VR
- **L-Grip + Y:** включить / выключить лазерную указку UI

### Горячие клавиши
- `F1`: центровка мира и HUD по взгляду
- `F11`: центровка только HUD по взгляду
- `F10`: включить / выключить лазерную указку UI
- `F12`: переключение 1-е лицо / 3-е лицо VR
- `F2`: показать / скрыть слой HUD
- `F3`: переключение Stereo / Mono
- `F4`: режим HUD (привязан к голове / зафиксирован по взгляду)
- `F5` / `F6`: уменьшить / увеличить масштаб мира (`WorldScale` / `FirstPersonWorldScale`)
- `F7` / `F8`: уменьшить / увеличить `CameraOffsetForward`
- `F9`: сохранить текущие настройки в `HatInTimeVR.ini`

---

## English

### Features
- **1st-Person & 3rd-Person Stereo 6DoF VR:** live toggle via `F12` or `L-Grip + X`. First-person mode sets a true child-scale view (`FirstPersonWorldScale=42.0`), tight near clip (`FirstPersonNearClip=3.0`), bypasses the near-camera dither transparency shader, and enables head-oriented movement (`HeadOrientedMovement=1`). Switching to 3rd-person restores vanilla animations (`BodyIKInThirdPerson=0`).
- **Full 6DoF Head, Arm & Sleeve IK:**
  - Exact 1:1 controller tracking using `GripPose` position and `AimPose` orientation (eliminates trigger-angle hand tilt).
  - Adaptive 2-bone arm IK (`MaxArmStretch=2.5`) with natural elbow pole placement.
  - Torso yaw constraint (`MaxTorsoYawOffsetDeg=45.0`) with smooth upper-spine twist.
  - Stabilized bell sleeve cuffs (`L_SleeveJNT` / `R_SleeveJNT`): strips PhysX jiggle and aligns cuffs cleanly along the palm direction without wrist-roll twist.
- **Physical VR Melee & Motion Gestures:**
  - Hold **Right Grip** in 1st-person to draw your umbrella/weapon and physically strike enemies and objects (`GripToAttack=1`, `GripStrikeVelocity=0.65`, `VRPhysicalMelee=1`), suppressing canned spin/lunge attack animations.
  - Physical crouching when ducking below recentered head height (`PhysicalCrouchEnabled=1`, threshold `0.40 m`).
  - Haptic feedback for strikes, gestures, UI clicks, and mode toggles.
- **Online Party VR Sync (25 Hz):** broadcasts VR head and hand poses to other modded peers (including flatscreen spectators via `SpectatorSyncWithoutHMD=1`). Fully compatible with vanilla Online Party players.
- **Universal OpenXR Support:** works with **Pico 4** (Virtual Desktop / VDXR & native OpenXR), **Meta Quest** (Link / Air Link / Virtual Desktop), **Valve Index**, **HTC Vive**, **Windows Mixed Reality**, and KHR Simple fallback.
- **Crisp Native Resolution & Anti-Blur:** renders at your OpenXR runtime's recommended per-eye resolution (`MatchOpenXRResolution=1`, e.g. `2112x2112` on VDXR), keeps a neatly sized desktop mirror (`DesktopMirrorMaxHeight=900`), and disables `MotionBlur`, `DepthOfField`, `TemporalAA`, and `OneFrameThreadLag` in memory.
- **Widescreen 16:9 Floating HUD & 3D Lasers:** renders the extracted 2D HUD as an uncropped `16:9` `XrCompositionLayerQuad` with stereoscopic D3D12 laser pointers, cursor dot, ray-plane mouse click injection, and gaze-aligned recentering.

### Requirements
- Windows 10 / 11 (64-bit).
- **A Hat in Time** (`HatinTimeGame.exe` build `12097`, 64-bit).
- In game **Graphics API** settings, choose **Default**, **DX9**, or **DX12** (do **not** select **Vulkan**).
- Start your OpenXR runtime before launching the game (e.g., Virtual Desktop Streamer with VDXR selected for Pico 4).

### Installation & Uninstall
1. Download `HatInTimeVR-v1.0.0.zip` from [Releases](https://github.com/galolonca/A-hat-in-time-vr-OpenXr-mod/releases/latest).
2. Extract `d3d9.dll` and `HatInTimeVR.ini` into:
   `...\steamapps\common\HatinTime\Binaries\Win64\`
3. Launch your OpenXR runtime/headset, then start the game.

To uninstall, delete `d3d9.dll` (and optionally `HatInTimeVR.ini` / `HatInTimeVR.log`) from `Binaries\Win64\`.
When building from source, `deploy.bat` and `uninstall.bat` auto-detect common Steam paths (or accept the `Binaries\Win64` path as the first argument).

### VR Controller Controls
- **Left Stick:** Move (head-oriented in 1st-person)
- **Right Stick:** Camera turn (smooth, or snap turn when `SnapTurnAngle > 0`)
- **Hold Right Grip (1st-person):** Draw umbrella/weapon and physically strike
- **Hold Left Grip + Right Stick:** D-Pad
- **A / B / X / Y:** Gamepad A / B / X / Y
- **Menu:** Start (also wakes UI laser pointer briefly)
- **Left / Right Trigger:** LT / RT (left-click in UI laser mode)
- **Left Grip:** LB (Right Grip acts as RB in 3rd-person)
- **L3 + R3** or **hold L-Grip + R-Grip (0.5s):** Recenter World & HUD to gaze
- **L-Grip + X:** Toggle 1st-Person / 3rd-Person VR
- **L-Grip + Y:** Toggle UI laser pointer

### Keyboard Hotkeys
- `F1`: Recenter World & HUD to gaze
- `F11`: Recenter HUD only to gaze
- `F10`: Toggle UI laser pointer
- `F12`: Toggle 1st-Person / 3rd-Person VR
- `F2`: Toggle HUD quad layer
- `F3`: Toggle Stereo / Mono
- `F4`: Toggle HUD head-locked / gaze-anchored
- `F5` / `F6`: Decrease / Increase `WorldScale` / `FirstPersonWorldScale`
- `F7` / `F8`: Decrease / Increase `CameraOffsetForward`
- `F9`: Save current settings to `HatInTimeVR.ini`

---

## Build from Source / Сборка из исходников

Requires **CMake 3.20+** and **Visual Studio 2022 (MSVC x64, MASM)**. OpenXR SDK (`release-1.1.65`) and MinHook (`v1.3.4`) are fetched automatically via `FetchContent` and linked statically (`/MT`).

```powershell
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
.\build\Release\vr_math_test.exe
```

After building, run `deploy.bat` (or pass the path to `HatinTime\Binaries\Win64` as an argument).
