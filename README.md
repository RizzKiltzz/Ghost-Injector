# Ghost Injector

Ghost Injector - утилита для внедрения DLL в процессы Windows x64 и x86, работает как на 64-битной, так и на 32-битной системе

## Скачать и запустить

Готовые сборки в разделе [Releases](../../releases/latest)

1. Скачайте нужную версию:
   - `Ghost-x64.exe` - для 64-битной Windows;
   - `Ghost-x86.exe` - для 32-битной Windows
2. Запустите exe - установка и дополнительные файлы не нужны
3. Впишите точное имя процесса с `.exe` или выберите процесс из списка, добавьте DLL и нажмите **Inject**

## Возможности

- **Manual Map:** ручной маппинг образа с релокациями, импортами и delay-импортами, TLS-колбэками, регистрацией таблиц раскрутки x64 и опциональным стиранием PE-заголовков
- **Строка процесса:** цель можно выбрать из списка (стрелка справа) или вписать вручную точное имя образа с `.exe`; кнопка **Select** обновляет список
- **Список DLL:** кнопки **Add DLL**, **Enable / Disable**, **Remove**, **Clear**; файлы можно перетаскивать в окно, несколько DLL внедряются по очереди, отключённые строки пропускаются
- **Окно Settings**:
  - выбор метода и **Advanced Settings** (`Hide threads from debugger`, `Manually map imports`, `Disable exception support`, `Disable SEH handler validation`);
  - пресеты скрамблера `None`, `Basic`, `Standard`, `Extreme`, `Custom` и **Advanced Scramble Settings**;
  - `Auto Inject`, `Close on inject`, `Stealth Inject`, задержки `Inject delay` и `Delay between`;
  - `Erase PE`, `Hide Module`;
  - цвета текста и фона (тема автоматически переключается между светлой и тёмной);
  - инструменты: **View Process Information**, **Scramble DLL**, **Start in Secure Mode**
- **Process Information:** модули и потоки выбранного процесса, выгрузка модуля (`Unload Module`) и завершение процесса (`Kill Process`)
- **Скрамблер DLL:** изменяет копию PE-образа (заголовки, секции, таблица импорта, отладочные данные), сохраняя его загружаемость; при обычном внедрении работает временная копия, исходная DLL не меняется
- **Secure Mode:** кнопка **Start in Secure Mode** в окне Settings запускает новый экземпляр с принудительным Stealth Inject (Manual Map + Erase PE) и выключенным скрамблером

## Использование GUI

1. Запустите `Ghost.exe`
2. Выберите процесс из списка или впишите в строку процесса точное имя с `.exe` либо PID - если процессов с одним именем несколько, по имени берётся самый новый (с наибольшим PID)
3. Добавьте одну или несколько DLL кнопкой **Add DLL** или перетащите файлы в окно
4. При необходимости выберите метод и включите **Erase PE headers** (доступно только для Manual Map)
5. Нажмите **Inject** - по завершении появится диалог с результатом

Если целевой процесс запущен с повышенными правами или защищён, запустите `Ghost.exe` от имени администратора; для обычных пользовательских процессов повышение прав не требуется

## Сборка из исходников

Требования: Visual Studio 2022 с рабочей нагрузкой «Разработка классических приложений на C++» (компоненты MSVC x64/x86) и CMake ≥ 3.20

```powershell
cmake -S . -B build/x64 -G "Visual Studio 17 2022" -A x64
cmake --build build/x64 --config Release
cmake -S . -B build/x86 -G "Visual Studio 17 2022" -A Win32
cmake --build build/x86 --config Release
```

Готовые файлы:

- `build\x64\Release\Ghost.exe` - 64-битная сборка; в неё автоматически встраивается x86-helper, собранный во вложенной сборке `build\x64\helper-x86`
- `build\x86\Release\Ghost.exe` - 32-битная сборка; в неё автоматически встраивается x64-helper, собранный во вложенной сборке `build\x86\helper-x64`

Опции CMake:

- `-DGHOST_EMBED_HELPER=OFF` - собрать одноархитектурный `Ghost.exe` без встроенного helper
- `-DGHOST_HELPER_ONLY=ON` - внутренняя опция для сборки только headless-движка (используется для helper)

Сборка идёт с `/W4 /permissive- /utf-8`, статическим CRT (`/MT`) и без предупреждений

## Структура проекта

```
Ghost-Injector/
├─ CMakeLists.txt            сборка x64/x86 и вложение helper-движка
├─ src/
│  ├─ common.h/.cpp          общие типы, RAII-хендлы, форматирование
│  ├─ processes.h/.cpp       перечисление процессов, модулей, потоков; архитектура
│  ├─ pe.h/.cpp              чтение файла и разбор PE-заголовков
│  ├─ target_process.h/.cpp  доступ к процессу-цели, разрешение экспортов
│  ├─ injector.h/.cpp        методы внедрения и выбор движка по архитектуре цели
│  ├─ manualmap.h/.cpp       ручной маппинг (TLS, unwind, SEH-валидация)
│  ├─ helper.h/.cpp          извлечение и запуск встроенного helper-процесса
│  ├─ settings.h             настройки сессии, опции и пресеты скрамблера
│  ├─ scrambler.h/.cpp       преобразование PE-образа DLL и запись файла
│  ├─ background.h/.cpp      декодирование встроенного фона (WIC) и градиент
│  ├─ gui.h/.cpp             логика главного окна, контролы, Auto Inject
│  ├─ gui_internal.h         общее состояние GUI и id контролов
│  ├─ gui_render.cpp         отрисовка фона, карточек, полей, кнопок и списков
│  ├─ settings_dialog.h/.cpp окна Settings, Advanced Settings, Scramble, Process Information
│  ├─ result_dialog.h/.cpp   мини-диалог результата внедрения
│  ├─ cli.h/.cpp             headless-движок для встроенного helper
│  ├─ main.cpp               точка входа GUI
│  └─ helper_main.cpp        точка входа headless-сборки helper
└─ res/
   ├─ app.rc, app.manifest, app.ico
   ├─ helper.rc              ресурсы helper-сборки (манифест)
   └─ background.png, jax_resources.h  фон окна и id ресурсов
```

## Примечания и ограничения

- Поддерживаются x64- и x86-цели; ARM64-цели не поддерживаются; разрядность DLL должна совпадать с разрядностью процесса-цели; на 32-битной Windows используйте `Ghost-x86.exe`
- Настройки окна Settings (включая цвета, пресет скрамблера и Auto Inject) хранятся в памяти процесса и не сохраняются между запусками
- Скрамблер поддерживает восемь преобразований; недоступные опции (`Modify assembly code`, `Shift section memory`, `Create new entrypoint`, `Move relocation table`, `Create fake debug directory`) показаны неактивными и не выполняются; скрамбленная DLL теряет цифровую подпись
- При Manual Map не выполняются инициализация TLS-индексов и данных `__declspec(thread)`, регистрация образа в PEB и обработка `DLL_THREAD_ATTACH`/`DLL_THREAD_DETACH` для новых потоков
- QueueUserAPC срабатывает только при alertable-ожидании в целевом процессе; при таймауте APC остаются в очереди
- Для защищённых процессов и процессов с повышенными правами может потребоваться запуск от имени администратора
- Встроенный helper извлекается в `%TEMP%\Ghost\ghost-helper-<arch>.exe`; если `%TEMP%` недоступен для записи, внедрение в процесс другой архитектуры завершится ошибкой
