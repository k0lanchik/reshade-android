# ReShade Android (GLES 3.x / arm64-v8a)

Нативный аналог ReShade для Android: инъектор пост-обработки OpenGL ES 3.x с
оверлеем Dear ImGui, реальным компилятором ReShade FX (`.fx` → GLSL → glslang →
SPIR-V → SPIRV-Cross GLES 3.20) и менеджером-приложением на Java.

> Текущая сборка **v1.0.1** реализует **Stage 1 + Stage 2**: GLES-хуки,
> ImGui-оверлей, перехват ввода, full-screen пайплайн FBO → эффекты → экран и
> захват глубины без `glReadPixels`. Vulkan-слой (Stage 4) и расширенные
> TBDR/патчер-функции (Stage 5) в этой версии оставлены как скелет в `src/vk/`
> и не активируются.

## Что нового в v1.0.1

- **Захват глубины**: для блита depth-буфера теперь создаётся текстура
  `GL_DEPTH24_STENCIL8` (аттачмент `GL_DEPTH_STENCIL_ATTACHMENT`), совпадающая
  по формату с `DEPTH24_STENCIL8`-renderbuffer'ом capture-FBO. Устранена ошибка
  `GL_INVALID_OPERATION` при `glBlitFramebuffer` глубины; эффекты с глубиной
  (DepthTest/MXAO/DOF/RTGI) получают реальный depth-буфер вместо очищенного.
  Depth-only форматы (`DEPTH_COMPONENT24/16`) оставлены как fallback.
- **Zygisk-модуль**: `reshade_assets.pack` читается в память в
  `preAppSpecialize` (пока доступен fd модуля) и распаковывается в
  `<data>/files/reshade` в `postAppSpecialize`. Убрана зависимость от
  `exemptFd()`, который неоднородно поддерживается разными Zygisk-реализациями.
- **Standalone / wrap.sh**: bootstrap ждёт маппинг classpath приложения
  (`/data/app/*.apk` в `/proc/self/maps`) после создания JavaVM — исключён
  аварийный `CHECK(runtime->IsStarted())` при раннем `AttachCurrentThread`;
  `LD_PRELOAD` снимается из окружения после загрузки; путь к библиотеке
  корректно извлекается из `/proc/self/maps`.
- **Трёхпальцевый жест**: меню переключается ровно один раз за жест, состояние
  отслеживания указателей сохраняется до поднятия всех пальцев; первый жест
  отправляет игре `ACTION_CANCEL`. Кнопка «FX» остаётся кликабельной при
  открытом меню и пробрасывает касание в Activity.
- **Компилятор FX**: добавлен обязательный `TProgram::link()` перед генерацией
  SPIR-V (фикс неявно размерных массивов и лишнего
  `SPV_EXT_descriptor_indexing` в SPIRV-Cross).
- **Хуки**: все proxy-функции ShadowHook в SHARED-режиме используют
  `SHADOWHOOK_STACK_SCOPE()`; хуки ставятся на `libGLESv1_CM.so`,
  `libGLESv2.so`, `libGLESv3.so` с дедупликацией; на Android 16/17
  (`shadowhook_compat.c`) отключён падающий bionic-linker хук — используются
  только адресные хуки уже загруженных GL-библиотек.
- **Manager**: определение Magisk / KernelSU / APatch и состояния Zygisk
  (встроенный в Magisk или Zygisk Next), обновлённые подсказки и статус.

## Возможности

- **Инъекция**
  - Zygisk-модуль (`zygisk/arm64-v8a.so`) с фильтрацией целей через
    `targets.conf` (`pkg`, `pkg.*`, `*`). Чтение конфига и `reshade_assets.pack`
    идёт в `preAppSpecialize` до перехода в домен приложения
    (SELinux-friendly), распаковка ассетов — в `postAppSpecialize`.
  - Автоматическая доставка шейдеров и текстур в приватную папку игры
    `<data>/files/reshade` через компактный архив `reshade_assets.pack`.
    Игре не нужны разрешения на память, а `/sdcard/ReShade` остаётся
    дополнительным путём.
  - Без root: `libreshade_android.so` с `JNI_OnLoad` и
    `__attribute__((constructor))` для `System.loadLibrary("reshade_android")`
    в патченном APK или `LD_PRELOAD` через `wrap.sh`.
- **Перехват EGL/GLES** (ShadowHook, inline):
  `eglMakeCurrent`, `eglSwapBuffers`, `eglSwapBuffersWithDamageKHR/EXT`,
  `eglDestroyContext`, `glBindFramebuffer`, `glGetIntegerv`, `glViewport`,
  `glClear`, `glClearBuffer*`, `glDrawArrays/Elements` (+ instanced, range,
  base vertex, indirect), `glBlitFramebuffer`.
- **Рендер-пайплайн**: рендер приложения в default FBO (0) прозрачно
  перенаправляется в offscreen FBO без `glReadPixels`; на `eglSwapBuffers`
  кадр блитится (`glBlitFramebuffer`) с переворотом Y в texture-цепочку,
  выполняются multi-pass эффекты с ping-pong RT, затем композит в реальный
  default framebuffer и отрисовка ImGui поверх. Глубина копируется блитом в
  depth-текстуру `GL_DEPTH24_STENCIL8` (без readback) и доступна эффектам как
  `ReShade::DepthBuffer` (`tex2D(...).x`, NEAREST).
- **ReShade FX**: препроцессор/парсер/кодоген из crosire/reshade v6.9.1,
  встроенные `BUFFER_WIDTH/HEIGHT`, `TIMER`, `FRAMECOUNT`, `KEY`, `MOUSE` в
  uniform-буфере; загрузка LUT/текстур через stb_image; hot-reload и
  `reshade.ini`. В комплекте `Vibrance.fx`, `CAS.fx`, `SMAA.fx`, `Bloom.fx`.
- **Оверлей**: Dear ImGui 1.91.9b + `imgui_impl_opengl3` + встроенный
  Java-контроллер (`OverlayController`, DEX в памяти). Плавающая кнопка «FX»,
  свайп тремя пальцами; при открытом меню касания перехватываются (кроме кнопки
  «FX»), при закрытом уходят игре.
- **Менеджер `ReShade Manager`** (Java-only, без AndroidX/Compose):
  статус root / root-менеджера / Zygisk / модуля / доступа к `/sdcard`,
  установка и обновление модуля через root, выбор целевых игр и запись
  `targets.conf`, развёртывание шейдеров в `/sdcard/ReShade`, экспорт
  `ReShade-Android-Module-v1.0.1.zip` и `libreshade_android-arm64-v8a.so` в
  `Download/ReShadeAndroid`, просмотр логов.

## Сборка (GitHub Actions)

Workflow `.github/workflows/build.yml` запускается на `push`/`workflow_dispatch`:

1. ставит JDK 17, Android SDK (platform 34, build-tools 34.0.0) и NDK r27c
   (`27.2.12479018`);
2. пересобирает встроенный DEX (`scripts/build_overlay_dex.sh`);
3. собирает `libreshade_android.so` и `libzygisk_reshade.so` через CMake + Ninja
   (arm64-v8a, Android 29, Release);
4. упаковывает Zygisk-модуль (`scripts/package_module.sh`);
5. собирает `ReShade-Manager-v1.0.1.apk` через Gradle 8.7 / AGP 8.5.2;
6. проверяет подпись `apksigner verify`, публикует артефакты, а на тегах `v*` —
   GitHub Release.

### Подпись release-APK

В настройках репозитория (`Settings → Secrets and variables → Actions`) задайте:

| Secret | Значение |
| --- | --- |
| `KEYSTORE_BASE64` | `base64 -w0 release.keystore` |
| `KEYSTORE_PASSWORD` | пароль хранилища |
| `KEY_ALIAS` | алиас ключа |
| `KEY_PASSWORD` | пароль ключа |

Если секреты не заданы, workflow подписывает APK debug-ключом (для форков).

Создание keystore локально:

```bash
keytool -genkeypair -v -keystore release.keystore -storetype PKCS12 \
  -alias reshade -keyalg RSA -keysize 2048 -validity 10000 \
  -storepass 'CHANGE_ME' -keypass 'CHANGE_ME' \
  -dname 'CN=ReShade Android, OU=ReShade, O=k0lanchik, L=City, C=RU'
base64 -w0 release.keystore | gh secret set KEYSTORE_BASE64
gh secret set KEYSTORE_PASSWORD
gh secret set KEY_ALIAS
gh secret set KEY_PASSWORD
```

### Локальная сборка без CI

```bash
export ANDROID_HOME=/path/to/android-sdk
export ANDROID_NDK_HOME=$ANDROID_HOME/ndk/27.2.12479018

bash scripts/build_overlay_dex.sh
cmake -S . -B build-native -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DCMAKE_BUILD_TYPE=Release
cmake --build build-native --target reshade_android zygisk_reshade -j"$(nproc)"
bash scripts/package_module.sh build-native build-module/ReShade-Android-Module-v1.0.1.zip

mkdir -p app/src/main/jniLibs/arm64-v8a app/src/main/assets
cp build-native/libreshade_android.so app/src/main/jniLibs/arm64-v8a/
cp build-module/ReShade-Android-Module-v1.0.1.zip app/src/main/assets/ReShade-Android-Module.zip

./gradlew :app:assembleRelease
# APK: app/build/outputs/apk/release/app-release.apk
```

> CMakeLists требует CMake ≥ 3.24; зависимости (ReShade FX, ImGui, ShadowHook,
> glslang, SPIRV-Cross, SPIRV-Headers) скачиваются через `FetchContent`.

## Установка

### Root + Zygisk (рекомендуется)

1. Установите APK `ReShade-Manager-v1.0.1.apk`.
2. Включите Zygisk в Magisk (или установите и включите Zygisk Next на
   KernelSU/APatch).
3. В Manager нажмите «Установить / обновить Zygisk-модуль» либо установите
   `ReShade-Android-Module-v1.0.1.zip` через Magisk → Модули → Установить из
   хранилища.
4. Перезагрузите устройство.
5. В Manager отметьте нужные игры (список сохраняется в
   `/data/adb/modules/reshade_android/targets.conf`) и запустите игру.
6. В игре нажмите плавающую кнопку «FX» или проведите тремя пальцами — откроется
   меню ImGui. Настройки сохраняются в
   `/data/data/<package>/files/reshade/reshade.ini`.

### Без root

1. В Manager нажмите «Экспорт libreshade.so» — файл появится в
   `/sdcard/Download/ReShadeAndroid/libreshade_android-arm64-v8a.so`
   (либо возьмите `libreshade_android.so` из релиза).
2. Патч APK: положите библиотеку как `lib/arm64-v8a/libreshade_android.so` и
   добавьте `System.loadLibrary("reshade_android")` в Application/Activity (smali),
   затем переподпишите APK.
3. Альтернатива — `wrap.sh` (APK с `android:extractNativeLibs="true"`):
   ```sh
   #!/system/bin/sh
   DIR=$(dirname "$0")
   export LD_PRELOAD="$DIR/libreshade_android.so"
   exec "$@"
   ```
   Положите `wrap.sh` (chmod 755) и `libreshade_android.so` в
   `lib/arm64-v8a/` APK (или в каталог `lib/arm64` установленного приложения,
   SELinux-контекст `u:object_r:apk_data_file:s0`). Runtime сам подхватывает
   `wrap.sh` из нативного каталога приложения; задавать `wrap.<package>` в
   `app_data_file` не нужно (и такой путь не исполняется из-за SELinux).
4. Разверните шейдеры в `/sdcard/ReShade` (кнопка в Manager) или скопируйте
   `Shaders/` и `Textures/` в `files/reshade` игры.

## Структура

```
app/                    Java-менеджер (framework-only Activity, Gradle/AGP 8.5.2)
java/                   OverlayController.java (встраивается в DEX)
src/
  entry/                reshade_android.cpp (standalone/JNI), zygisk_module.cpp
  gl/                   gl_loader, gl_hooks (ShadowHook), shadowhook_compat.c,
                        gl_renderer (FBO/эффекты/ImGui)
  core/                 config, log, fx_compiler, engine, ui (ImGui)
  android/              overlay.cpp (JNI-мост, загрузка DEX), overlay_dex.inc
  vk/                   скелет Vulkan-рендерера/слоя (не активирован в v1.0.1)
  compat/               charconv_compat.hpp (NDK libc++)
module/                 module.prop, customize.sh, targets.conf, reshade.ini
shaders/ textures/      встроенная база .fx и LUT-текстур
scripts/                build_overlay_dex.sh, package_module.sh, pack_assets.py
.github/workflows/      CI-сборка APK + Zygisk-модуля
```

## Ограничения v1.0.1

- Только `arm64-v8a`, OpenGL ES 3.x. Vulkan-слой и игры на Vulkan пока не
  перехватываются (исходники `src/vk/*` — скелет, цель CMake не входит в
  релизную сборку).
- Захват глубины работает для игр, рисующих в default framebuffer (0), который
  перенаправляется инжектором; глубина внутренних FBO приложения не
  захватывается. Формат depth-текстуры подбирается под `DEPTH24_STENCIL8`
  capture-FBO (fallback — `DEPTH_COMPONENT24/16`); на нестандартных GLES-драйверах
  возможна деградация до очищенной глубины с предупреждением в логе.
- `glInvalidateFramebuffer`/явные `DONT_CARE`-loadOp и профилирование TBDR
  (Stage 5) не реализованы; используется blit-путь без `glReadPixels`.
- Встроенный патчер APK/подпись (apksig/dexlib2/AXML) в Manager не входят —
  экспортируется готовая библиотека и модуль.
- Инъекция в приложения с античитом/защитой от хуков может блокироваться игрой;
  используйте только в разрешённых сценариях.
