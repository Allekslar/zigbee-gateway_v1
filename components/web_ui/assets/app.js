/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

(function () {
  const byId = (id) => document.getElementById(id);
  const log = (...args) => console.log("[web-ui]", ...args);
  const withDefault = (value, fallback) => (value === null || value === undefined ? fallback : value);
  const defaultHttpTimeoutMs = 8000;
  const pollHttpTimeoutMs = 4000;
  const otaPollTimeoutMs = 20 * 60 * 1000;
  const wifiConnectTimeoutMs = 40000;
  const noShortAddr = 0xffff; // a saved device the gateway has not heard from since it started
  const lowBatteryPercent = 15;

  // [Ukrainian, English]. {name} is replaced by a value.
  const TEXTS = {
    signInTitle: ["Вхід", "Sign in"],
    setupTitle: ["Створіть пароль адміністратора", "Create the administrator password"],
    pressTitle: ["Натисніть кнопку BOOT на платі", "Press the BOOT button on the board"],
    expiredTitle: ["Час налаштування минув", "Setup time is over"],
    wifiTitle: ["Підключіть шлюз до Wi-Fi", "Connect the gateway to Wi-Fi"],
    doneTitle: ["Залишився останній крок", "One last step"],

    addressWarning: [
      "За цією адресою можна лише переглядати дані. Щоб налаштовувати шлюз, керувати пристроями або вийти, відкрийте",
      "At this address you can only view data. To change settings, control devices or sign out, open",
    ],
    adminPassword: ["Пароль адміністратора", "Administrator password"],
    signIn: ["Увійти", "Sign in"],
    deviceCode: ["Код пристрою", "Device code"],
    deviceCodeHint: [
      "Відскануйте другий QR-код на наклейці або введіть код із неї. Пробіли не важливі.",
      "Scan the second QR code on the label or type the code printed on it. Spaces do not matter.",
    ],
    codeFromLabel: ["Код пристрою прочитано з наклейки", "Device code read from the label"],
    newPassword: ["Новий пароль", "New password"],
    newPasswordHint: ["Щонайменше 8 символів", "At least 8 characters"],
    repeatPassword: ["Повторіть пароль", "Repeat the password"],
    showPassword: ["Показати пароль", "Show the password"],
    createPassword: ["Створити пароль", "Create the password"],
    back: ["Назад", "Back"],
    checkAgain: ["Перевірити ще раз", "Check again"],
    network: ["Мережа", "Network"],
    searchAgain: ["Шукати ще раз", "Search again"],
    networkName: ["Назва мережі", "Network name"],
    wifiPassword: ["Пароль мережі", "Network password"],
    connect: ["Підключити", "Connect"],
    skip: ["Пропустити", "Skip"],
    otherNetwork: ["Інша мережа", "Another network"],
    openNetwork: ["без пароля", "no password"],
    chooseNetwork: ["Вибрати мережу ще раз", "Choose the network again"],
    doneStepWifi: ["Підключіть телефон або комп’ютер до домашньої мережі.", "Connect your phone or computer to your home network."],
    doneStepOpen: ["Відкрийте", "Open"],

    sessionEnded: ["Сеанс завершився. Увійдіть ще раз.", "Your session has ended. Sign in again."],
    unreachable: ["Шлюз не відповідає. Пробую ще раз…", "Could not reach the gateway. Retrying…"],
    enterPassword: ["Введіть пароль адміністратора.", "Enter the administrator password."],
    tooManyAttempts: ["Забагато спроб. Спробуйте через {seconds} с.", "Too many attempts. Try again in {seconds} s."],
    tryNow: ["Можна спробувати ще раз.", "You can try again now."],
    wrongPassword: ["Неправильний пароль.", "Wrong password."],
    tooManySessions: [
      "Відкрито забагато сеансів. Вийдіть на іншому пристрої або зачекайте 15 хвилин.",
      "Too many open sessions. Sign out elsewhere or wait 15 minutes.",
    ],
    signInFailed: ["Не вдалося увійти: {reason}", "Sign-in failed: {reason}"],
    signInNow: ["Пароль створено. Увійдіть із ним.", "The password is created. Sign in with it."],
    pressedBeforeBack: [
      "Кнопку вже було натиснуто, тож шлюз зберіг пароль, який ви ввели. Увійдіть із ним.",
      "The button was already pressed, so the gateway saved the password you had entered. Sign in with it.",
    ],
    otherPassword: [
      "Адміністратора вже створено, але з іншим паролем. Увійдіть із ним.",
      "There is already an administrator, with a different password. Sign in with that one.",
    ],
    continueAtAddress: [
      "Пароль створено. Щоб підключити Wi-Fi, відкрийте шлюз за адресою нижче й увійдіть.",
      "The password is created. To connect to Wi-Fi, open the gateway at the address below and sign in.",
    ],

    setupIntro: ["З ним ви входитимете у вебінтерфейс шлюзу.", "You will use it to sign in to the gateway."],
    codeInvalid: ["Введіть код пристрою з наклейки повністю.", "Enter the complete device code from the label."],
    codeWrong: ["Код не від цього шлюзу. Перевірте наклейку.", "This code is not for this gateway. Check the label."],
    passwordShort: ["Пароль закороткий: треба щонайменше 8 символів.", "The password is too short: use at least 8 characters."],
    passwordLong: ["Пароль задовгий.", "The password is too long."],
    passwordsDiffer: ["Паролі не збігаються.", "The passwords do not match."],
    pressIntro: [
      "Так шлюз переконається, що ви поруч. Кнопку RESET не натискайте. Сторінка продовжить сама.",
      "This shows the gateway that you are next to it. Do not press RESET. The page continues by itself.",
    ],
    pressTimeout: ["Кнопку не було натиснуто. Спробуйте ще раз.", "The button was not pressed. Try again."],
    setupLost: ["Шлюз не відповідає. Перевірте, чи ви в його мережі.", "The gateway does not respond. Check that you are on its network."],
    setupFailed: [
      "Шлюз не зміг створити пароль. Спробуйте ще раз. Якщо не допоможе, зверніться до того, хто готував плату: на ній може бракувати заводських даних.",
      "The gateway could not create the password. Try again. If that does not help, contact whoever prepared the board: its factory data may be missing.",
    ],
    expiredHelp: [
      "Вимкніть і знову ввімкніть живлення шлюзу. Після запуску на налаштування є 10 хвилин.",
      "Turn the gateway's power off and on. After it starts, you have 10 minutes to set it up.",
    ],

    searching: ["Шукаю мережі…", "Searching for networks…"],
    searchFailed: ["Не вдалося знайти мережі. Спробуйте ще раз або введіть назву.", "Could not find networks. Search again or type the name."],
    chooseHomeNetwork: ["Виберіть домашню мережу.", "Choose your home network."],
    connecting: ["Підключаю. Це може тривати до 40 секунд…", "Connecting. This can take up to 40 seconds…"],
    connectFailed: ["Не вдалося підключитися. Перевірте пароль мережі.", "Could not connect. Check the network password."],
    wifiPasswordShort: ["Пароль Wi-Fi має щонайменше 8 символів.", "A Wi-Fi password has at least 8 characters."],
    wifiPasswordLong: ["Назва мережі або пароль задовгі.", "The network name or password is too long."],
    connected: ["Шлюз підключено до мережі «{ssid}».", "The gateway is connected to “{ssid}”."],
    connectLost: [
      "Зв’язок зі шлюзом перервався. Якщо його мережа зникла, він уже підключився до «{ssid}».",
      "The connection to the gateway was lost. If its network is gone, it has joined “{ssid}”.",
    ],

    sections: ["Розділи", "Sections"],
    devicesTitle: ["Пристрої", "Devices"],
    networkTitle: ["Мережа", "Network"],
    updatesTitle: ["Оновлення", "Updates"],
    settingsTitle: ["Параметри", "Settings"],
    signOut: ["Вийти", "Sign out"],
    close: ["Закрити", "Close"],
    cancel: ["Скасувати", "Cancel"],
    save: ["Зберегти", "Save"],
    state: ["Стан", "State"],
    loading: ["Завантажую…", "Loading…"],

    switchKind: ["Вимикач", "Switch"],
    temperatureKind: ["Температура", "Temperature"],
    motionKind: ["Рух", "Motion"],
    contactKind: ["Двері або вікно", "Door or window"],
    otherKind: ["Пристрій", "Device"],
    stateOn: ["Увімкнено", "On"],
    stateOff: ["Вимкнено", "Off"],
    turningOn: ["Вмикаю…", "Turning on…"],
    turningOff: ["Вимикаю…", "Turning off…"],
    motionYes: ["Є рух", "Motion"],
    motionNo: ["Немає руху", "No motion"],
    contactOpen: ["Відчинено", "Open"],
    contactClosed: ["Зачинено", "Closed"],
    noLink: ["Немає зв’язку", "No connection"],
    online: ["На зв’язку", "Connected"],
    notResponding: ["Не відповідає", "Not responding"],
    noRecentData: ["Давно немає даних", "No recent data"],
    removing: ["Видаляється…", "Being removed…"],
    tamper: ["Корпус відкрито", "Case opened"],
    battery: ["Батарея", "Battery"],
    batteryLevel: ["Батарея {percent}%", "Battery {percent}%"],
    batteryLow: ["Батарея розряджена", "Battery low"],

    allOnline: ["Усі пристрої на зв’язку", "All devices are connected"],
    noDevices: ["Пристроїв ще немає", "No devices yet"],
    noDevicesHelp: ["Натисніть «Додати», щоб підключити перший.", "Press “Add” to connect the first one."],
    oneOffline: ["Один пристрій не відповідає", "One device is not responding"],
    manyOffline: ["Не відповідають пристрої: {count}", "Devices not responding: {count}"],
    oneStale: ["Один пристрій давно не надсилав даних", "One device has sent no data for a while"],
    manyStale: ["Давно не надсилали даних пристрої: {count}", "Devices that sent no data for a while: {count}"],
    andMore: ["{names} і ще {count}", "{names} and {count} more"],
    alsoStale: ["Давно немає даних: {names}.", "No recent data: {names}."],
    restOnline: ["Решта {count} на зв’язку.", "The other {count} are connected."],
    oneRestOnline: ["Ще один на зв’язку.", "The other one is connected."],
    gatewayLost: ["Шлюз не відповідає", "The gateway does not respond"],
    listUnreadable: ["Не вдалося прочитати список пристроїв", "The list of devices could not be read"],
    gatewayLostHelp: ["Показую останні відомі дані й пробую ще раз.", "Showing the last known data and trying again."],

    add: ["Додати", "Add"],
    addDevice: ["Додати пристрій", "Add a device"],
    joinIntro: [
      "Увімкніть на пристрої режим підключення: зазвичай треба кілька секунд тримати його кнопку. Потім почніть пошук.",
      "Put the device into pairing mode: usually you hold its button for a few seconds. Then start the search.",
    ],
    searchTime: ["Скільки шукати", "Search for"],
    minute1: ["1 хвилину", "1 minute"],
    minutes2: ["2 хвилини", "2 minutes"],
    minutes4: ["4 хвилини", "4 minutes"],
    startSearch: ["Почати пошук", "Start the search"],
    startingSearch: ["Починаю пошук…", "Starting the search…"],
    joinSearching: ["Шукаю нові пристрої. Це вікно можна закрити.", "Searching for new devices. You can close this window."],
    secondsLeft: ["Залишилося {seconds} с", "{seconds} s left"],
    seconds: ["{seconds} с", "{seconds} s"],
    joinFound: ["Пошук завершено. Знайдено нових пристроїв: {count}.", "The search is over. New devices found: {count}."],
    joinNothing: [
      "Нових пристроїв не знайдено. Піднесіть пристрій ближче до шлюзу й спробуйте ще раз.",
      "No new devices found. Move the device closer to the gateway and try again.",
    ],
    joinFailed: ["Не вдалося почати пошук: {reason}", "Could not start the search: {reason}"],

    address: ["Адреса", "Address"],
    model: ["Модель", "Model"],
    manufacturer: ["Виробник", "Manufacturer"],
    signal: ["Сигнал", "Signal"],
    control: ["Керування", "Control"],
    turnOn: ["Увімкнути", "Turn on"],
    turnOff: ["Вимкнути", "Turn off"],
    notConfirmed: ["{device}: пристрій не підтвердив команду.", "{device}: the device did not confirm the command."],
    powerFailed: ["{device}: команду не виконано: {reason}", "{device}: the command failed: {reason}"],
    deviceNameLabel: ["Назва пристрою", "Device name"],
    deviceNameHelp: ["До 32 знаків. Залиште порожньою, щоб прибрати назву.", "Up to 32 characters. Leave it empty to remove the name."],
    changeName: ["Змінити назву", "Change the name"],
    removeDevice: ["Видалити пристрій", "Remove the device"],
    removeQuestion: ["Видалити пристрій зі шлюзу? Щоб повернути його, доведеться підключати заново.", "Remove the device from the gateway? To use it again, you will have to add it anew."],
    removeForce: ["Видалити, навіть якщо пристрій не відповість", "Remove it even if the device does not answer"],
    remove: ["Видалити", "Remove"],
    removeSent: ["Шлюз видаляє пристрій.", "The gateway is removing the device."],
    removeFailed: ["Не вдалося видалити: {reason}", "Could not remove it: {reason}"],

    homeWifi: ["Домашній Wi-Fi", "Home Wi-Fi"],
    savedNetwork: ["Збережена мережа", "Saved network"],
    notSaved: ["Не збережено", "None"],
    mqttServer: ["Сервер MQTT", "MQTT server"],
    linkUp: ["Підключено", "Connected"],
    linkDown: ["Не підключено", "Not connected"],
    turnedOff: ["Вимкнено", "Turned off"],
    checkNow: ["Перевірити зараз", "Check now"],
    checked: ["Стан мережі оновлено.", "The network state is up to date."],
    changeNetwork: ["Підключити до іншої мережі", "Connect to another network"],
    findNetworks: ["Знайти мережі", "Find networks"],
    chooseNew: ["Виберіть мережу.", "Choose a network."],
    rememberNetwork: ["Запам’ятати мережу", "Remember the network"],
    networkLost: [
      "Зв’язок зі шлюзом перервався. Якщо він перейшов до «{ssid}», підключіться до тієї самої мережі.",
      "The connection to the gateway was lost. If it has moved to “{ssid}”, join the same network.",
    ],

    firmware: ["Прошивка", "Firmware"],
    installedVersion: ["Встановлена версія", "Installed version"],
    newVersion: ["Нова версія", "New version"],
    downloadProgress: ["Завантаження", "Download"],
    installUpdate: ["Встановити оновлення", "Install an update"],
    updateFile: ["Файл оновлення", "Update file"],
    updateFileHint: ["Підписаний файл ota-manifest.json", "The signed ota-manifest.json file"],
    chooseFile: ["Вибрати файл", "Choose a file"],
    install: ["Встановити", "Install"],
    otaIdle: ["Оновлення не запущене", "No update is running"],
    otaQueued: ["Готуюся до завантаження…", "Preparing to download…"],
    otaDownloading: ["Завантажую: {percent}%", "Downloading: {percent}%"],
    otaDownloadingBytes: ["Завантажую: {size} КБ", "Downloading: {size} KB"],
    otaSwitching: ["Перевірено, перемикаю на нову версію…", "Verified, switching to the new version…"],
    otaRebooting: ["Встановлено, шлюз перезапускається…", "Installed, the gateway is restarting…"],
    otaFailedState: ["Останнє оновлення не вдалося: {reason}", "The last update failed: {reason}"],
    otaKeepPower: ["Не вимикайте живлення шлюзу.", "Do not turn off the gateway."],
    otaChooseFile: ["Виберіть файл оновлення.", "Choose the update file."],
    otaFailed: ["Оновлення не встановлено: {reason}", "The update was not installed: {reason}"],
    otaRestart: [
      "Оновлення встановлено. Шлюз перезапуститься сам, після цього треба буде увійти знову.",
      "The update is installed. The gateway restarts by itself; after that you will have to sign in again.",
    ],
    otaRolledBack: [
      "Шлюз перезапустився, але працює попередня версія. Нова, імовірно, не змогла запуститися.",
      "The gateway has restarted with the previous version. The new one probably could not start.",
    ],
    otaUnknown: [
      "Не вдалося дізнатися, чим закінчилося оновлення. Перевірте встановлену версію вище.",
      "The result of the update is not known. Check the installed version above.",
    ],
    otaDone: ["Оновлення встановлено.", "The update is installed."],

    deviceCommands: ["Команди пристроям", "Device commands"],
    commandTimeout: ["Чекати на відповідь, мс", "Wait for an answer, ms"],
    commandRetries: ["Повторних спроб, від 0 до 5", "Retries, from 0 to 5"],
    timeoutInvalid: ["Час очікування має бути цілим числом, більшим за нуль.", "The waiting time must be a whole number above zero."],
    retriesInvalid: ["Повторних спроб може бути від 0 до 5.", "The number of retries must be from 0 to 5."],
    saved: ["Збережено.", "Saved."],
    saveFailed: ["Не вдалося зберегти: {reason}", "Could not save: {reason}"],
    zigbeeChannel: ["Канал Zigbee", "Zigbee channel"],
    channelNow: ["Зараз мережа на каналі {channel}.", "The network is on channel {channel} now."],
    channelMoving: [
      "Мережа переходить з каналу {channel} на {next}. Поки додаються пристрої, перехід чекає, а після невдачі повторюється.",
      "The network is moving from channel {channel} to {next}. The move waits while devices are being added and is repeated if it fails.",
    ],
    channelNone: ["Мережі Zigbee ще немає.", "There is no Zigbee network yet."],
    channelHint: [
      "Міняйте канал, якщо поруч працює ще один шлюз Zigbee або пристрої часто зникають. Під час переходу пристрої можуть зникнути на кілька хвилин, на батарейках – довше. Деякі зникають пізніше, коли в них вимкнуть живлення, бо шукають шлюз на старому каналі. Якщо пристрій не повернеться, додайте його знову.",
      "Change the channel if another Zigbee gateway is nearby or devices often disappear. During the move devices may be gone for a few minutes, battery devices for longer. Some disappear later, when their power is switched off, because they look for the gateway on the old channel. If a device does not come back, add it again.",
    ],
    channelNew: ["Новий канал", "New channel"],
    channelMove: ["Змінити канал", "Change the channel"],
    channelSame: ["Цей канал уже вибрано.", "This channel is already chosen."],
    technicalDetails: ["Технічні подробиці", "Technical details"],
    lastCommand: ["Остання команда", "Last command"],
    command0: ["Ще не було", "None yet"],
    command1: ["Виконано", "Done"],
    command2: ["Немає відповіді", "No answer"],
    command3: ["Помилка", "Failed"],
    reconnectFailures: ["Невдалі підключення до Wi-Fi", "Failed Wi-Fi connections"],
    revisions: ["Ревізії: пристрої / мережа / параметри", "Revisions: devices / network / settings"],
    lastRequest: ["Останній запит", "Last request"],
    signOutFailed: ["Не вдалося вийти: {reason}", "Could not sign out: {reason}"],
    loadFailed: ["Не вдалося отримати дані: {reason}", "Could not load the data: {reason}"],
    pageError: ["Помилка на сторінці: {reason}", "Page error: {reason}"],

    // Reasons, by the gateway's error code. An unknown code is shown as it is.
    noAnswer: ["шлюз не відповідає", "the gateway does not respond"],
    err_read_only: ["за цією адресою можна лише переглядати дані", "at this address you can only view data"],
    err_operation_timeout: ["шлюз не встиг відповісти", "the gateway took too long"],
    err_no_capacity: ["шлюзу бракує вільної пам’яті, спробуйте трохи пізніше", "the gateway is short of memory, try again a little later"],
    err_busy: ["шлюз зайнятий, спробуйте ще раз", "the gateway is busy, try again"],
    err_unauthenticated: ["сеанс завершився", "the session has ended"],
    err_invalid_json: ["відповідь шлюзу пошкоджена", "the gateway's answer is damaged"],
    err_failed: ["шлюз повідомив про помилку", "the gateway reported an error"],
    err_join_failed: [
      "якщо мережа шлюзу для налаштування ще працює, спершу підключіть його до Wi-Fi",
      "if the gateway's own setup network is still on, connect it to Wi-Fi first",
    ],
    err_init_failed: ["не вдалося запустити клієнт", "the client could not start"],
    err_start_failed: ["не вдалося запустити клієнт", "the client could not start"],
    err_subscribe_failed: ["сервер не дозволив підписатися на команди", "the server refused the command subscription"],
    err_not_manifest: ["це не файл оновлення", "this is not an update file"],
    err_download_failed: ["не вдалося завантажити файл", "the download failed"],
    err_verify_failed: ["завантажений файл пошкоджено", "the downloaded file is damaged"],
    err_apply_failed: ["не вдалося записати нову версію", "the new version could not be written"],
    err_invalid_signature: ["підпис файлу неправильний", "the file's signature is wrong"],
    err_signature_required: ["файл не підписано", "the file is not signed"],
    err_downgrade_rejected: ["ця версія не новіша за встановлену", "this version is not newer than the installed one"],
    err_invalid_name: ["у назві є недопустимі знаки", "the name has characters that are not allowed"],
    err_name_too_long: ["назва задовга", "the name is too long"],
    err_unknown_device: ["шлюз більше не знає цього пристрою", "the gateway no longer knows this device"],
    err_storage_failed: ["шлюз не зміг записати дані", "the gateway could not store the data"],
    err_other_device: ["файл призначено для іншого пристрою", "the file is for a different device"],
  };

  function initialLanguage() {
    try {
      const saved = window.localStorage.getItem("zgw-language");
      if (saved === "uk" || saved === "en") {
        return saved;
      }
    } catch (_error) {
      // storage is blocked: use the browser's language
    }
    return /^uk\b/i.test(String(window.navigator.language || "")) ? "uk" : "en";
  }

  let language = initialLanguage();
  function text(key, values) {
    const entry = TEXTS[key];
    if (!entry) {
      return "";
    }
    return entry[language === "uk" ? 0 : 1].replace(/\{(\w+)\}/g, function (_match, name) {
      const value = withDefault(values && values[name], "");
      return String(typeof value === "function" ? value() : value); // a function: a value that is translated too
    });
  }

  const byteLength = (value) => new TextEncoder().encode(value).length;

  // --- Messages -----------------------------------------------------------

  const errorAliases = {
    project_mismatch: "other_device",
    board_mismatch: "other_device",
    chip_target_mismatch: "other_device",
    schema_mismatch: "other_device",
    manifest_invalid: "not_manifest",
    invalid_ota_manifest: "not_manifest",
    invalid_ota_request: "not_manifest",
    invalid_url: "not_manifest",
    command_rejected: "busy",
    internal_error: "failed",
    ota_error: "failed",
    remove_failed: "failed",
    scan_failed: "failed",
    connect_failed: "failed",
    snapshot_unavailable: "failed",
  };

  function codeText(code) {
    const name = /_queue_full$/.test(code) ? "busy" : errorAliases[code] || code;
    return text("err_" + name) || code;
  }

  // For the {reason} of a message: translated again when the language changes.
  function reason(error) {
    const code = String((error && error.message) || error || "unknown");
    return function () {
      if (TEXTS["err_" + code] || !isConnectionError(error)) {
        return codeText(code);
      }
      return text("noAnswer");
    };
  }

  const toastElement = byId("toast");
  let toastTimer = null;

  function toast(key, isError, values) {
    const message = text(key, values);
    log("message:", message);
    // An open dialog covers everything outside it.
    (document.querySelector("dialog[open]") || document.body).append(toastElement);
    toastElement.hidden = false;
    toastElement.classList.toggle("error", Boolean(isError));
    toastElement.textContent = message;
    window.clearTimeout(toastTimer);
    toastTimer = window.setTimeout(hideToast, isError ? 8000 : 4000);
  }

  function hideToast() {
    toastElement.hidden = true;
  }

  // Messages next to a form. They stay, so they follow the language.
  const notes = new Map();

  function setNote(element, key, isError, values) {
    notes.set(element, { key: key, values: values });
    element.classList.toggle("error", Boolean(isError));
    setText(element, text(key, values));
  }

  // Leaves an unchanged text alone: screen readers announce every change.
  function setText(element, value) {
    if (element.textContent !== value) {
      element.textContent = value;
    }
  }

  function setDebug(message) {
    const line = new Date().toLocaleTimeString() + " " + String(message);
    log("debug:", line);
    byId("tech-request").textContent = line;
  }

  function bind(element, eventName, handler) {
    if (!element) {
      log("Missing UI element for event:", eventName);
      return;
    }
    element.addEventListener(eventName, handler);
  }

  window.addEventListener("error", function (event) {
    log("window error:", event.message, "at", event.filename + ":" + event.lineno);
    toast("pageError", true, { reason: event.message });
  });
  window.addEventListener("unhandledrejection", function (event) {
    log("unhandled rejection:", event.reason);
    toast("pageError", true, { reason: (event.reason && event.reason.message) || event.reason });
  });

  // Session state for the v1 control plane. The legacy /api/* surface this
  // UI calls is authenticated in production exactly like the v1 routes, so
  // every mutation needs the CSRF token that GET /api/v1/auth/session
  // hands out alongside the session cookie.
  let csrfToken = "";
  let sessionActive = false;
  let gatewayOrigin = ""; // the one address the gateway accepts commands from

  // Sessions end while the page is open (timeout, device restart), and signing
  // in from another tab replaces the CSRF token.
  async function requestJson(url, options) {
    const sentToken = csrfToken; // another request may refresh it meanwhile
    try {
      return await sendJson(url, options);
    } catch (error) {
      if (url === "/api/v1/auth/login" || url === "/api/v1/auth/session") {
        throw error;
      }
      if (error && error.status === 401 && sessionActive) {
        showLogin("sessionEnded", false);
      }
      if (error && error.message === "csrf_or_origin_invalid") {
        const session = await sendJson("/api/v1/auth/session");
        const token = String(withDefault(session && session.csrf_token, ""));
        if (token === sentToken) {
          const refused = new Error("read_only");
          refused.code = "read_only";
          renderAddressWarning();
          throw refused;
        }
        csrfToken = token;
        return await sendJson(url, options);
      }
      throw error;
    }
  }

  async function sendJson(url, options) {
    log("request:start", url, options && options.method ? options.method : "GET");
    setDebug("request:start " + String(options && options.method ? options.method : "GET") + " " + url);
    const requestOptions = Object.assign({ cache: "no-store", credentials: "same-origin" }, options || {});
    const requestMethod = String(requestOptions.method || "GET").toUpperCase();
    if (requestMethod !== "GET" && csrfToken) {
      requestOptions.headers = Object.assign({}, requestOptions.headers || {}, { "X-CSRF-Token": csrfToken });
    }
    const timeoutCandidate = Number(withDefault(requestOptions.timeoutMs, defaultHttpTimeoutMs));
    const timeoutMs = Number.isFinite(timeoutCandidate) && timeoutCandidate > 0 ? timeoutCandidate : defaultHttpTimeoutMs;
    delete requestOptions.timeoutMs;

    const controller = typeof AbortController !== "undefined" ? new AbortController() : null;
    if (controller !== null) {
      requestOptions.signal = controller.signal;
    }

    let response;
    let text = "";
    let raceTimeoutHandle = null;
    try {
      const fetchPromise = fetch(url, requestOptions);
      const timeoutPromise = new Promise(function (_resolve, reject) {
        raceTimeoutHandle = window.setTimeout(function () {
          if (controller !== null) {
            controller.abort();
          }
          const timeoutError = new Error("request_timeout");
          timeoutError.code = "timeout";
          reject(timeoutError);
        }, timeoutMs);
      });
      response = await Promise.race([fetchPromise, timeoutPromise]);
      text = await response.text();
      setDebug("request:response " + String(response.status) + " " + url);
    } catch (error) {
      if (error && error.name === "AbortError") {
        const timeoutError = new Error("request_timeout");
        timeoutError.code = "timeout";
        setDebug("request:timeout " + url);
        throw timeoutError;
      }
      setDebug("request:error " + url + " " + String(error && error.message ? error.message : error));
      throw error;
    } finally {
      if (raceTimeoutHandle !== null) {
        window.clearTimeout(raceTimeoutHandle);
      }
    }

    log("request:response", url, response.status, text);
    let payload = {};
    if (text) {
      try {
        payload = JSON.parse(text);
      } catch (_error) {
        payload = { error: "invalid_json" };
      }
    }

    if (!response.ok) {
      gatewayOrigin = response.headers.get("X-Gateway-Origin") || gatewayOrigin;
      const reason = payload && payload.error ? payload.error : "request_failed";
      const error = new Error(reason);
      error.status = response.status;
      error.retryAfter = Number(response.headers.get("Retry-After")) || 0;
      error.payload = payload;
      error.setup = response.headers.get("X-Setup") || "";
      throw error;
    }

    if (payload.error === "invalid_json") {
      throw refusal("invalid_json");
    }
    return payload;
  }

  function sleep(ms) {
    return new Promise(function (resolve) {
      window.setTimeout(resolve, ms);
    });
  }

  function extractRequestId(payload) {
    const requestId = Number(withDefault(payload && payload.request_id, payload && payload.correlation_id));
    if (!Number.isFinite(requestId) || requestId <= 0) {
      throw new Error("invalid_request_id");
    }
    return requestId;
  }

  // The gateway did not answer. Browsers word this differently, so the text of
  // the error says nothing.
  function isConnectionError(error) {
    return Boolean(error) && !error.status && error.code !== "read_only";
  }

  async function pollNetworkResult(requestId, timeoutMs, pollIntervalMs, onPending) {
    const startedAt = Date.now();
    const timeout = Number.isFinite(timeoutMs) && timeoutMs > 0 ? timeoutMs : 5000;
    const interval = Number.isFinite(pollIntervalMs) && pollIntervalMs > 0 ? pollIntervalMs : 150;

    while (Date.now() - startedAt <= timeout) {
      let result = null;
      try {
        result = await requestJson(
          "/api/network/result?request_id=" + String(requestId) + "&_ts=" + String(Date.now()),
          { method: "GET", timeoutMs: pollHttpTimeoutMs }
        );
      } catch (error) {
        if (isConnectionError(error)) {
          await sleep(interval);
          continue;
        }
        throw error;
      }
      if (Boolean(result.ready)) {
        return result;
      }
      if (typeof onPending === "function") {
        onPending(result);
      }
      await sleep(interval);
    }

    throw new Error("operation_timeout");
  }

  // --- Devices ------------------------------------------------------------

  const summaryTitle = byId("summary-title");
  const summaryText = byId("summary-text");
  const joinUi = {
    open: byId("join-open"),
    openText: byId("join-open-text"),
    dialog: byId("join-dialog"),
    note: byId("join-note"),
    left: byId("join-left"),
    form: byId("join-form"),
    submit: byId("join-submit"),
    found: byId("join-found"),
  };
  const deviceUi = {
    dialog: byId("device-dialog"),
    title: byId("device-title"),
    view: byId("device-view"),
    facts: byId("device-facts"),
    control: byId("device-control"),
    on: byId("device-on"),
    off: byId("device-off"),
    remove: byId("device-remove"),
    nameOpen: byId("device-rename"),
    nameForm: byId("name-form"),
    name: byId("device-name"),
    nameNote: byId("name-note"),
    removeForm: byId("remove-form"),
    removeForce: byId("remove-force"),
  };
  let devicesData = null; // the last answer of /api/devices
  let devicesLoadInFlight = false;
  let devicesLoadInFlightSince = 0;
  let devicesFailures = 0;
  let devicesUnreadable = false;
  let joinPollTimer = null;
  let joinSubmitInFlight = false;
  let joinKnown = null; // addresses known before the search; null: no search was started here
  let shownDevice = null; // device_id of the device in the dialog
  const pendingPower = new Map(); // short address -> { on, startedAt, sentAt, changedMind }
  const powerSending = new Set(); // short addresses with a command being sent
  const seenOn = new Set(); // short addresses of devices that have been on
  const tiles = new Map();

  const deviceList = () => (devicesData && Array.isArray(devicesData.devices) ? devicesData.devices : []);
  const hasAddress = (device) => device.short_addr !== noShortAddr;
  const shownInDialog = () => deviceList().find((device) => device.device_id === shownDevice);
  const addressText = (device) =>
    hasAddress(device) ? "0x" + Number(device.short_addr).toString(16).toUpperCase().padStart(4, "0") : "";

  // The gateway does not say what a device is, so its data has to tell.
  function deviceKind(device) {
    const contact = device.contact || {};
    if (contact.state === "open" || contact.state === "closed") {
      return "contact";
    }
    if (device.occupancy === "occupied" || device.occupancy === "not_occupied") {
      return "motion";
    }
    // A plug may measure temperature too. Once seen on, it stays a switch.
    if (device.power_on) {
      seenOn.add(device.short_addr);
    }
    if (seenOn.has(device.short_addr) && hasAddress(device)) {
      return "switch";
    }
    if (Number.isFinite(device.temperature_c)) {
      return "temperature";
    }
    // Something on a battery that has reported nothing yet is hardly a switch.
    return Number.isFinite(device.battery && device.battery.percent) ? "other" : "switch";
  }

  function deviceName(device) {
    if (device.name) {
      return device.name;
    }
    const address = addressText(device);
    const kind = text(deviceKind(device) + "Kind");
    return address ? kind + ", " + address : kind;
  }

  function temperatureText(value) {
    const options = { minimumFractionDigits: 1, maximumFractionDigits: 1 };
    return Number(value).toLocaleString(language, options) + " °C";
  }

  function deviceValue(device, kind) {
    const pending = pendingPower.get(device.short_addr);
    if (pending) {
      return text(pending.on ? "turningOn" : "turningOff");
    }
    if (!device.online) {
      return text("noLink");
    }
    switch (kind) {
      case "temperature":
        return temperatureText(device.temperature_c);
      case "contact":
        return text(device.contact.state === "open" ? "contactOpen" : "contactClosed");
      case "motion":
        return text(device.occupancy === "occupied" ? "motionYes" : "motionNo");
      case "switch":
        return text(device.power_on ? "stateOn" : "stateOff");
      default:
        return text("online");
    }
  }

  // The line at the bottom of a tile: what needs attention, else the battery.
  function deviceNote(device) {
    const percent = device.battery ? device.battery.percent : null;
    const temperature =
      Number.isFinite(device.temperature_c) && deviceKind(device) !== "temperature" ? temperatureText(device.temperature_c) : "";
    const level = Number.isFinite(percent) ? text("batteryLevel", { percent: percent }) : "";
    const low = Boolean(device.contact && device.contact.battery_low) || (level && percent <= lowBatteryPercent);
    if (device.force_remove_armed) {
      return { warn: true, text: text("removing") };
    }
    if (!device.online) {
      return { warn: true, text: text("notResponding") };
    }
    if (device.contact && device.contact.tamper) {
      return { warn: true, text: text("tamper") };
    }
    if (device.stale) {
      return { warn: true, text: text("noRecentData") };
    }
    if (low) {
      return { warn: true, text: level || text("batteryLow") };
    }
    return { warn: false, text: [temperature, level].filter(Boolean).join(", ") || text("online") };
  }

  function createTile() {
    const element = document.createElement("article");
    element.className = "tile";
    element.innerHTML =
      '<div class="tile-top"><svg class="icon" aria-hidden="true"><use /></svg><button type="button" class="switch" role="switch"></button></div>' +
      '<button type="button" class="tile-open"><span class="tile-name"></span><strong></strong><span class="tile-foot"></span></button>';
    const tile = {
      device: null,
      element: element,
      icon: element.querySelector("use"),
      toggle: element.querySelector(".switch"),
      open: element.querySelector(".tile-open"),
      name: element.querySelector(".tile-name"),
      value: element.querySelector("strong"),
      foot: element.querySelector(".tile-foot"),
    };
    tile.toggle.addEventListener("click", function () {
      setPower(tile.device, tile.toggle.getAttribute("aria-checked") !== "true");
    });
    tile.open.addEventListener("click", function () {
      openDevice(tile.device);
    });
    return tile;
  }

  function updateTile(tile, device) {
    const kind = deviceKind(device);
    const pending = pendingPower.get(device.short_addr);
    const on = pending ? pending.on : Boolean(device.power_on);
    const isSwitch = kind === "switch";
    const note = deviceNote(device);
    tile.device = device;
    tile.element.classList.toggle("on", isSwitch && on && Boolean(device.online || pending));
    tile.icon.setAttribute("href", "#i-" + (isSwitch ? "power" : kind));
    tile.toggle.hidden = !isSwitch || !hasAddress(device);
    tile.toggle.setAttribute("aria-checked", String(on));
    tile.toggle.setAttribute("aria-label", deviceName(device));
    setText(tile.name, deviceName(device));
    setText(tile.value, deviceValue(device, kind));
    setText(tile.foot, note.text);
    tile.foot.classList.toggle("warn", note.warn);
  }

  // Tiles are updated in place: the list is polled every few seconds, and a
  // rebuilt tile would lose the focus and swallow a tap that is under way.
  function renderDevices() {
    const used = new Set();
    deviceList().forEach(function (device, index) {
      const key = device.device_id;
      let tile = tiles.get(key);
      if (!tile) {
        tile = createTile();
        tiles.set(key, tile);
      }
      used.add(key);
      updateTile(tile, device);
      const place = byId("tiles").children[index];
      if (place !== tile.element) {
        byId("tiles").insertBefore(tile.element, place || null);
      }
    });
    tiles.forEach(function (tile, key) {
      if (!used.has(key)) {
        tile.element.remove();
        tiles.delete(key);
      }
    });
    renderSummary();
    renderJoin();
    renderDeviceDialog();
  }

  function renderSummary() {
    const devices = deviceList();
    const offline = devices.filter((device) => !device.online);
    const stale = devices.filter((device) => device.online && device.stale);
    const rest = devices.length - offline.length - stale.length;
    const names = function (list) {
      const first = list.slice(0, 3).map(deviceName).join("; ");
      return list.length > 3 ? text("andMore", { names: first, count: list.length - 3 }) : first;
    };
    let title = "allOnline";
    let details = "";
    let troubled = [];
    if (devicesFailures >= 2) {
      title = "gatewayLost";
      details = text("gatewayLostHelp");
    } else if (devicesUnreadable) {
      title = "listUnreadable";
    } else if (!devicesData) {
      title = "loading";
    } else if (devices.length === 0) {
      title = "noDevices";
      details = text("noDevicesHelp");
    } else if (offline.length > 0) {
      troubled = offline;
      title = offline.length === 1 ? "oneOffline" : "manyOffline";
    } else if (stale.length > 0) {
      troubled = stale;
      title = stale.length === 1 ? "oneStale" : "manyStale";
    }
    if (troubled.length > 0) {
      const parts = [names(troubled) + "."];
      if (troubled === offline && stale.length > 0) {
        parts.push(text("alsoStale", { names: names(stale) }));
      }
      if (rest > 0) {
        parts.push(text(rest === 1 ? "oneRestOnline" : "restOnline", { count: rest }));
      }
      details = parts.join(" ");
    }
    setText(summaryTitle, text(title, { count: troubled.length }));
    summaryTitle.classList.toggle("warn", troubled.length > 0 || title === "gatewayLost" || title === "listUnreadable");
    setText(summaryText, details);
  }

  async function loadDevices() {
    if (devicesLoadInFlight) {
      return;
    }
    const startedAt = Date.now();
    devicesLoadInFlight = true;
    devicesLoadInFlightSince = startedAt;
    try {
      devicesData = await requestJson("/api/devices", { method: "GET", timeoutMs: pollHttpTimeoutMs });
      devicesFailures = 0;
      devicesUnreadable = false;
      settlePendingPower(startedAt);
      renderDevices();
    } catch (error) {
      if (isConnectionError(error)) {
        devicesFailures += 1;
        renderSummary();
      } else if (error.message === "invalid_json") {
        devicesUnreadable = true;
        renderSummary();
      }
      throw error;
    } finally {
      if (devicesLoadInFlightSince === startedAt) {
        devicesLoadInFlight = false;
      }
    }
  }

  // The gateway sends a command again before it gives up.
  function powerFeedbackMs() {
    const timeout = Number(withDefault(configData && configData.command_timeout_ms, 5000));
    const retries = Number(withDefault(configData && configData.max_command_retries, 1));
    return Math.max(8000, timeout * (retries + 1) + 3000);
  }

  // `askedAt`: when the list was requested.
  function settlePendingPower(askedAt) {
    pendingPower.forEach(function (pending, shortAddr) {
      const device = deviceList().find((entry) => entry.short_addr === shortAddr);
      const expired = Date.now() - pending.startedAt > powerFeedbackMs();
      // After a change of mind the old state may equal the new wish: do not
      // take it for a confirmation before the gateway has the new command.
      const current = !pending.changedMind || (pending.sentAt !== 0 && askedAt >= pending.sentAt);
      if (!device || (current && Boolean(device.power_on) === pending.on)) {
        pendingPower.delete(shortAddr);
      } else if (expired) {
        pendingPower.delete(shortAddr);
        toast("notConfirmed", true, { device: deviceName(device) });
      }
    });
  }

  // The switch stays usable while a command is on its way: the last wish wins.
  // Commands for one device are sent one after another to keep their order.
  async function setPower(device, on) {
    const shortAddr = device.short_addr;
    const earlier = pendingPower.get(shortAddr);
    if (earlier && earlier.on === on) {
      return;
    }
    pendingPower.set(shortAddr, { on: on, startedAt: Date.now(), sentAt: 0, changedMind: Boolean(earlier) });
    renderDevices();
    if (powerSending.has(shortAddr)) {
      return; // the loop below sends it next
    }
    powerSending.add(shortAddr);
    let sent = null;
    try {
      while (pendingPower.has(shortAddr) && pendingPower.get(shortAddr) !== sent) {
        sent = pendingPower.get(shortAddr);
        await sendPower(device, sent);
      }
    } finally {
      powerSending.delete(shortAddr);
    }
    // A device usually confirms within a few tenths of a second.
    [200, 600, 1200, 2000].forEach(function (delay) {
      window.setTimeout(function () {
        if (pendingPower.get(shortAddr) === sent && sessionActive && !wifiBusy) {
          loadDevices().catch(logFailure);
        }
      }, delay);
    });
  }

  async function sendPower(device, pending) {
    const shortAddr = device.short_addr;
    const wanted = () => sessionActive && pendingPower.get(shortAddr) === pending;
    pending.startedAt = Date.now();
    // Without an answer nobody knows whether the command arrived. Sending the
    // same state again does no harm.
    for (let attempt = 0; attempt < 3 && wanted(); attempt += 1) {
      try {
        await requestJson("/api/devices/power", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify({ short_addr: shortAddr, power_on: pending.on }),
          timeoutMs: pollHttpTimeoutMs,
        });
        pending.startedAt = pending.sentAt = Date.now();
        return;
      } catch (error) {
        if (!isConnectionError(error)) {
          if (pendingPower.get(shortAddr) === pending) {
            pendingPower.delete(shortAddr);
            renderDevices();
            toast("powerFailed", true, { device: deviceName(device), reason: reason(error) });
          }
          return;
        }
        logFailure(error);
      }
      await new Promise((resolve) => window.setTimeout(resolve, 500));
    }
  }

  function openDevice(device) {
    shownDevice = device.device_id;
    showDevicePart(deviceUi.view);
    deviceUi.control.open = ["switch", "other"].includes(deviceKind(device));
    renderDeviceDialog();
    deviceUi.dialog.showModal();
  }

  function showDevicePart(shown) {
    [deviceUi.view, deviceUi.nameForm, deviceUi.removeForm].forEach((part) => (part.hidden = part !== shown));
  }

  function renderDeviceDialog() {
    if (shownDevice === null) {
      return;
    }
    const device = shownInDialog();
    if (!device) {
      deviceUi.dialog.close(); // removed
      return;
    }
    const kind = deviceKind(device);
    const note = deviceNote(device);
    const battery = device.battery || {};
    const contact = device.contact ? device.contact.state : "";
    const batteryText = [
      Number.isFinite(battery.percent) ? battery.percent + "%" : "",
      Number.isFinite(battery.voltage_mv) ? battery.voltage_mv + " mV" : "",
    ].filter(Boolean).join(", ");
    const signalText = [
      Number.isFinite(device.rssi) ? device.rssi + " dBm" : "",
      Number.isFinite(device.lqi) ? "LQI " + device.lqi : "",
    ].filter(Boolean).join(", ");
    const rows = [
      ["state", note.warn ? note.text : text("online")],
      ["switchKind", kind === "switch" || device.power_on ? text(device.power_on ? "stateOn" : "stateOff") : ""],
      ["contactKind", contact === "open" ? text("contactOpen") : contact === "closed" ? text("contactClosed") : ""],
      ["motionKind", device.occupancy === "occupied" ? text("motionYes") : device.occupancy === "not_occupied" ? text("motionNo") : ""],
      ["temperatureKind", Number.isFinite(device.temperature_c) ? temperatureText(device.temperature_c) : ""],
      ["battery", batteryText],
      ["signal", signalText],
      ["manufacturer", device.manufacturer],
      ["model", device.model],
      ["address", addressText(device)],
    ];
    setText(deviceUi.title, device.name || text(kind + "Kind"));
    deviceUi.control.hidden = !hasAddress(device);
    deviceUi.remove.hidden = !hasAddress(device);
    const pending = pendingPower.get(device.short_addr);
    const on = pending ? pending.on : Boolean(device.power_on);
    deviceUi.on.setAttribute("aria-pressed", String(on));
    deviceUi.off.setAttribute("aria-pressed", String(!on));
    // The next step stands out, not the present state. The other button still
    // works: what is shown may lag behind the device.
    deviceUi.on.classList.toggle("quiet", on);
    deviceUi.off.classList.toggle("quiet", !on);
    deviceUi.remove.disabled = Boolean(device.force_remove_armed);
    const content = JSON.stringify([language, rows]);
    if (deviceUi.facts.dataset.content === content) {
      return;
    }
    deviceUi.facts.dataset.content = content;
    deviceUi.facts.textContent = "";
    rows.forEach(function (row) {
      if (row[1]) {
        const line = document.createElement("div");
        const name = document.createElement("dt");
        const value = document.createElement("dd");
        name.textContent = text(row[0]);
        value.textContent = row[1];
        line.append(name, value);
        deviceUi.facts.append(line);
      }
    });
  }

  function openNameForm() {
    deviceUi.name.value = shownInDialog().name || "";
    setNote(deviceUi.nameNote, "", false);
    showDevicePart(deviceUi.nameForm);
    deviceUi.name.focus();
  }

  async function saveDeviceName(event) {
    event.preventDefault();
    const id = shownInDialog().device_id;
    const name = deviceUi.name.value.trim();
    const buttons = deviceUi.nameForm.querySelectorAll("button");
    buttons.forEach((button) => (button.disabled = true));
    setNote(deviceUi.nameNote, "", false);
    try {
      await requestJson("/api/devices/name", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ device_id: id, name: name }),
      });
      const device = deviceList().find((entry) => entry.device_id === id);
      if (device) {
        device.name = name; // the next answer of the gateway is seconds away
        renderDevices();
      }
      if (shownDevice === id) {
        showDevicePart(deviceUi.view);
        deviceUi.title.focus();
      }
      toast("saved", false);
      loadDevices().catch(logFailure);
    } catch (error) {
      if (shownDevice === id) {
        setNote(deviceUi.nameNote, "saveFailed", true, { reason: reason(error) });
      } else {
        toast("saveFailed", true, { reason: reason(error) }); // the dialog was closed meanwhile
      }
    } finally {
      buttons.forEach((button) => (button.disabled = false));
    }
  }

  async function removeDevice(event) {
    event.preventDefault();
    const shortAddr = shownInDialog().short_addr;
    const force = deviceUi.removeForce.checked;
    const buttons = deviceUi.removeForm.querySelectorAll("button");
    buttons.forEach((button) => (button.disabled = true));
    try {
      const accepted = await requestJson("/api/devices/remove", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ short_addr: shortAddr, force_remove: force, force_remove_timeout_ms: 5000 }),
      });
      const result = await pollNetworkResult(extractRequestId(accepted), 8000, 200);
      if (!result.ok) {
        throw refusal(result.error, "remove_failed");
      }
      deviceUi.dialog.close();
      toast("removeSent", false);
      window.setTimeout(function () {
        loadDevices().catch(logFailure);
      }, 1500);
    } catch (error) {
      toast("removeFailed", true, { reason: reason(error) });
    } finally {
      buttons.forEach((button) => (button.disabled = false));
    }
  }

  // The gateway answered, and the answer is no.
  function refusal(code, fallback) {
    const error = new Error(String(code || fallback));
    error.status = 200;
    return error;
  }

  function logFailure(error) {
    log("background request failed:", error && error.message ? error.message : error);
  }

  // --- Adding a device ----------------------------------------------------

  const joinIsOpen = () => Boolean(devicesData && devicesData.join_window_open);

  function renderJoin() {
    const open = joinIsOpen();
    const seconds = Math.max(0, Number(withDefault(devicesData && devicesData.join_window_seconds_left, 0)));
    setText(joinUi.openText, text(open ? "seconds" : "add", { seconds: seconds }));
    joinUi.open.setAttribute("aria-label", text("addDevice"));
    joinUi.form.hidden = open;
    joinUi.left.hidden = !open;
    setText(joinUi.left, text("secondsLeft", { seconds: seconds }));
    const found = joinKnown ? deviceList().filter((device) => hasAddress(device) && !joinKnown.has(device.short_addr)) : [];
    const names = found.map(deviceName);
    if (names.join("|") !== joinUi.found.dataset.names) {
      joinUi.found.dataset.names = names.join("|");
      joinUi.found.textContent = "";
      names.forEach(function (name) {
        const item = document.createElement("li");
        item.textContent = name;
        joinUi.found.append(item);
      });
    }
    joinUi.found.hidden = found.length === 0;
    if (open) {
      if (joinPollTimer === null) {
        joinPollTimer = window.setInterval(function () {
          if (sessionActive) {
            loadDevices().catch(logFailure);
          }
        }, 1000);
      }
      joinUi.wasOpen = true;
      setNote(joinUi.note, "joinSearching", false);
      return;
    }
    if (joinPollTimer !== null) {
      window.clearInterval(joinPollTimer);
      joinPollTimer = null;
    }
    if (joinUi.wasOpen) {
      joinUi.wasOpen = false;
      joinUi.finished = Boolean(joinKnown);
      setNote(joinUi.note, "joinIntro", false);
    }
    if (joinUi.finished) { // a device can still turn up a little later
      setNote(joinUi.note, found.length > 0 ? "joinFound" : "joinNothing", false, { count: found.length });
    }
  }

  function openJoinDialog() {
    if (!joinIsOpen()) {
      joinKnown = null;
      joinUi.finished = false;
      setNote(joinUi.note, "joinIntro", false);
    }
    renderJoin();
    joinUi.dialog.showModal();
  }

  async function submitJoin(event) {
    event.preventDefault();
    if (joinSubmitInFlight) {
      return;
    }
    joinSubmitInFlight = true;
    byId("join-title").focus(); // the button is about to be disabled and hidden
    joinUi.submit.disabled = true;
    joinUi.finished = false;
    joinKnown = new Set(deviceList().map((device) => device.short_addr));
    setNote(joinUi.note, "startingSearch", false);
    try {
      const accepted = await requestJson("/api/devices/join", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ duration_seconds: Number(byId("join-duration").value) }),
      });
      const result = await pollNetworkResult(extractRequestId(accepted), 5000, 150);
      if (!result.ok) {
        throw refusal(result.error, "join_failed");
      }
      devicesData = Object.assign({ devices: [] }, devicesData, {
        join_window_open: true,
        join_window_seconds_left: Number(withDefault(result.duration_seconds, byId("join-duration").value)),
      });
      renderJoin();
      loadDevices().catch(logFailure);
    } catch (error) {
      if (error && error.message === "join_window_already_open") {
        loadDevices().catch(logFailure);
        return;
      }
      joinKnown = null;
      const code = error && error.message === "failed" ? refusal("join_failed") : error;
      setNote(joinUi.note, "joinFailed", true, { reason: reason(code) });
    } finally {
      joinSubmitInFlight = false;
      joinUi.submit.disabled = false;
    }
  }

  // --- Network ------------------------------------------------------------

  let networkData = null;
  let savedNetwork = null;
  let wifiBusy = false;

  // The setup page and the network page show the same choice of networks.
  function wifiForm(prefix, list) {
    return {
      list: list,
      ssidRow: byId(prefix + "-ssid-row"),
      ssid: byId(prefix + "-ssid"),
      passwordRow: byId(prefix === "setup" ? "setup-wifi-password-row" : "wifi-password-row"),
      password: byId(prefix === "setup" ? "setup-wifi-password" : "wifi-password"),
    };
  }
  const homeWifi = wifiForm("wifi", byId("wifi-networks"));

  function selectedNetwork(form) {
    const radio = form.list.querySelector("input:checked");
    if (!radio || radio.value === "other") {
      return { ssid: radio ? form.ssid.value : "", open: false, other: Boolean(radio) };
    }
    return { ssid: radio.dataset.ssid, open: radio.dataset.open === "true", other: false };
  }

  function updateNetworkFields(form) {
    const selected = selectedNetwork(form);
    form.ssidRow.hidden = !selected.other;
    form.passwordRow.hidden = selected.open;
  }

  function renderNetworks(form, networks) {
    const strongest = new Map();
    networks.forEach(function (network) {
      const known = strongest.get(network.ssid);
      if (network.ssid && (!known || network.rssi > known.rssi)) {
        strongest.set(network.ssid, network);
      }
    });
    const list = Array.from(strongest.values()).sort((a, b) => b.rssi - a.rssi);
    form.list.textContent = "";
    list.concat([null]).forEach(function (network) {
      const label = document.createElement("label");
      const radio = document.createElement("input");
      const name = document.createElement("span");
      radio.type = "radio";
      radio.name = "network";
      if (network) {
        radio.value = "listed";
        radio.dataset.ssid = network.ssid;
        radio.dataset.open = String(Boolean(network.is_open));
        name.textContent = network.ssid; // anyone in radio range chooses this text
      } else {
        radio.value = "other";
        radio.checked = list.length === 0;
        name.dataset.t = "otherNetwork";
        name.textContent = text("otherNetwork");
      }
      label.append(radio, name);
      if (network && network.is_open) {
        const note = document.createElement("small");
        note.dataset.t = "openNetwork";
        note.textContent = text("openNetwork");
        label.append(note);
      }
      form.list.append(label);
    });
    updateNetworkFields(form);
  }

  // Returns what to connect to, or { error } with the text to show.
  function chosenNetwork(form) {
    const network = selectedNetwork(form);
    const password = network.open ? "" : form.password.value;
    if (!network.ssid) {
      return { error: "chooseNew" };
    }
    // An empty password is allowed for a typed name: that network may be open.
    if ((password || !network.other) && !network.open && byteLength(password) < 8) {
      return { error: "wifiPasswordShort" };
    }
    if (byteLength(network.ssid) > 32 || byteLength(password) > 64) {
      return { error: "wifiPasswordLong" };
    }
    return { ssid: network.ssid, password: password };
  }

  async function scanNetworks() {
    const accepted = await requestJson("/api/network/scan");
    const result = await pollNetworkResult(extractRequestId(accepted), 25000, 500);
    if (!result.ok || !Array.isArray(result.networks)) {
      throw refusal(result.error, "scan_failed");
    }
    return result.networks;
  }

  async function connectNetwork(ssid, password, save) {
    const accepted = await requestJson("/api/network/connect", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ ssid: ssid, password: password, save_credentials: save }),
    });
    return pollNetworkResult(extractRequestId(accepted), wifiConnectTimeoutMs, 700);
  }

  function renderNetwork() {
    if (networkData) {
      const mqtt = networkData.mqtt || {};
      const mqttError = String(withDefault(mqtt.last_connect_error, "none"));
      const wifi = text(networkData.connected ? "linkUp" : "linkDown");
      const mqttState = text(!mqtt.enabled ? "turnedOff" : mqtt.connected ? "linkUp" : "linkDown");
      const showError = mqtt.enabled && !mqtt.connected && mqttError !== "none";
      setText(byId("network-connected"), wifi);
      setText(byId("overview-wifi"), wifi);
      setText(byId("mqtt-state"), mqttState + (showError ? ": " + codeText(mqttError) : ""));
      setText(byId("overview-mqtt"), mqttState);
      setText(byId("mqtt-broker"), String(mqtt.broker_endpoint || ""));
      byId("mqtt-broker-row").hidden = !mqtt.enabled || !mqtt.broker_endpoint;
    }
    if (savedNetwork) {
      setText(byId("network-saved"), savedNetwork.saved ? String(savedNetwork.ssid || "–") : text("notSaved"));
    }
  }

  async function loadNetwork() {
    networkData = await requestJson("/api/network", { method: "GET", timeoutMs: pollHttpTimeoutMs });
    renderNetwork();
    renderTechnical();
  }

  async function loadSavedNetwork() {
    const accepted = await requestJson("/api/network/credentials/status", { method: "GET", timeoutMs: pollHttpTimeoutMs });
    const result = await pollNetworkResult(extractRequestId(accepted), 2000, 100);
    if (result.ok) {
      savedNetwork = result;
      renderNetwork();
    }
  }

  async function checkNetwork() {
    const button = byId("network-refresh");
    button.disabled = true;
    try {
      await requestJson("/api/network/refresh", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: "{}",
      });
      await loadNetwork();
      await loadSavedNetwork();
      toast("checked", false);
    } catch (error) {
      toast("loadFailed", true, { reason: reason(error) });
    } finally {
      button.disabled = false;
    }
  }

  function setHomeWifiBusy(busy) {
    wifiBusy = busy;
    byId("wifi-scan").disabled = busy;
    byId("wifi-submit").disabled = busy;
  }

  async function searchHomeNetworks() {
    const note = byId("wifi-note");
    setHomeWifiBusy(true);
    setNote(note, "searching", false);
    try {
      renderNetworks(homeWifi, await scanNetworks());
      setNote(note, "chooseNew", false);
    } catch (error) {
      renderNetworks(homeWifi, []);
      setNote(note, "searchFailed", true);
    } finally {
      byId("wifi-list").hidden = false;
      byId("wifi-details").hidden = false;
      setHomeWifiBusy(false);
    }
  }

  async function submitHomeWifi(event) {
    event.preventDefault();
    if (wifiBusy) {
      return;
    }
    const note = byId("wifi-note");
    const network = chosenNetwork(homeWifi);
    if (network.error) {
      setNote(note, network.error, true);
      return;
    }
    setHomeWifiBusy(true);
    setNote(note, "connecting", false);
    try {
      const result = await connectNetwork(network.ssid, network.password, byId("wifi-save").checked);
      if (!result.ok) {
        throw refusal(result.error, "connect_failed");
      }
      homeWifi.password.value = "";
      setNote(note, "connected", false, { ssid: network.ssid });
      await loadNetwork().catch(logFailure);
      await loadSavedNetwork().catch(logFailure);
    } catch (error) {
      if (error && error.code === "read_only") {
        setNote(note, "err_read_only", true);
      } else if (isConnectionError(error)) {
        setNote(note, "networkLost", true, { ssid: network.ssid });
      } else {
        setNote(note, "connectFailed", true);
      }
    } finally {
      setHomeWifiBusy(false);
    }
  }

  // --- Settings -----------------------------------------------------------

  let configData = null;
  let configEdited = false; // do not overwrite what is being typed

  function renderConfig() {
    if (configData && !configEdited) {
      byId("config-timeout").value = String(withDefault(configData.command_timeout_ms, ""));
      byId("config-retries").value = String(withDefault(configData.max_command_retries, ""));
    }
    renderChannel();
    renderTechnical();
  }

  // --- Zigbee channel

  let channelEdited = false;
  let channelSending = false;
  const channelIsMoving = () =>
    Boolean(configData && configData.zigbee_channel_chosen) && configData.zigbee_channel !== configData.zigbee_channel_chosen;

  function renderChannel() {
    const now = Number(withDefault(configData && configData.zigbee_channel, 0));
    const chosen = Number(withDefault(configData && configData.zigbee_channel_chosen, 0));
    const select = byId("channel-select");
    if (!select.options.length) {
      for (let channel = 11; channel <= 26; channel += 1) {
        select.append(new Option(String(channel), String(channel)));
      }
    }
    if (configData && !channelEdited) {
      select.value = String(chosen || now || 13);
    }
    byId("channel-submit").disabled = !configData || channelSending;
    const key = !now ? "channelNone" : channelIsMoving() ? "channelMoving" : "channelNow";
    setText(byId("channel-now"), configData ? text(key, { channel: now, next: chosen }) : "");
  }

  async function submitChannel(event) {
    event.preventDefault();
    const note = byId("channel-note");
    const channel = Number(byId("channel-select").value);
    if (!configData) {
      return;
    }
    if (channel === (configData.zigbee_channel_chosen || configData.zigbee_channel)) {
      setNote(note, "channelSame", false);
      return;
    }
    channelSending = true;
    renderChannel();
    try {
      await requestJson("/api/config", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ zigbee_channel: channel }),
      });
      setNote(note, "saved", false);
      configData = Object.assign({}, configData, { zigbee_channel_chosen: channel });
      channelEdited = false;
      renderConfig();
    } catch (error) {
      setNote(note, "saveFailed", true, { reason: reason(error) });
    } finally {
      channelSending = false;
      renderChannel();
    }
  }

  function renderTechnical() {
    const status = configData ? configData.last_command_status : null;
    const revision = (data) => String(withDefault(data && data.revision, "–"));
    setText(byId("tech-command"), status === null ? "–" : text("command" + status) || String(status));
    setText(byId("tech-reconnects"), String(withDefault(configData && configData.autoconnect_failures, "–")));
    setText(byId("tech-revisions"), [devicesData, networkData, configData].map(revision).join(" / "));
  }

  async function loadConfig() {
    configData = await requestJson("/api/config", { method: "GET", timeoutMs: pollHttpTimeoutMs });
    renderConfig();
  }

  async function submitConfig(event) {
    event.preventDefault();
    const note = byId("config-note");
    const timeout = Number(byId("config-timeout").value);
    const retriesText = byId("config-retries").value;
    const retries = Number(retriesText);
    if (!Number.isInteger(timeout) || timeout < 1 || timeout > 0xffffffff) {
      setNote(note, "timeoutInvalid", true);
      return;
    }
    if (!retriesText || !Number.isInteger(retries) || retries < 0 || retries > 5) {
      setNote(note, "retriesInvalid", true);
      return;
    }
    byId("config-submit").disabled = true;
    try {
      await requestJson("/api/config", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ command_timeout_ms: timeout, max_command_retries: retries }),
      });
      setNote(note, "saved", false);
      // Not read back at once: the gateway applies the change a moment later.
      configData = Object.assign({}, configData, { command_timeout_ms: timeout, max_command_retries: retries });
      configEdited = false;
      renderConfig();
    } catch (error) {
      setNote(note, "saveFailed", true, { reason: reason(error) });
    } finally {
      byId("config-submit").disabled = false;
    }
  }

  // --- Updates ------------------------------------------------------------

  let otaData = null;
  let otaSubmitInFlight = false;
  // An update whose end this page has not seen: { version, installed }.
  let otaExpected = null;

  const otaIsActive = () =>
    Boolean(otaData) && ["queued", "downloading", "switch_pending", "reboot_pending"].includes(otaData.stage);

  function otaStateText() {
    const bytes = Number(withDefault(otaData.downloaded_bytes, 0));
    switch (otaData.stage) {
      case "queued":
        return text("otaQueued");
      case "downloading":
        return otaData.image_size_known
          ? text("otaDownloading", { percent: Number(withDefault(otaData.progress_percent, 0)) })
          : text("otaDownloadingBytes", { size: Math.round(bytes / 1024) });
      case "switch_pending":
        return text("otaSwitching");
      case "reboot_pending":
        return text("otaRebooting");
      case "failed":
        return text("otaFailedState", { reason: codeText(String(withDefault(otaData.last_error, "failed"))) });
      default:
        return text("otaIdle");
    }
  }

  function renderOta() {
    const active = otaIsActive();
    const file = byId("ota-manifest").files[0];
    byId("ota-submit").disabled = otaSubmitInFlight || active;
    setText(byId("ota-file"), file ? file.name : text("chooseFile"));
    if (!otaData) {
      return;
    }
    const current = String(otaData.current_version || "–");
    const target = String(otaData.target_version || "");
    const progress = byId("ota-progress");
    setText(byId("ota-current"), current);
    setText(byId("ota-target"), target);
    byId("ota-target-row").hidden = !target || otaData.stage === "idle";
    setText(byId("ota-stage"), otaStateText());
    setText(byId("overview-firmware"), active ? otaStateText() : current);
    progress.hidden = !active;
    if (otaData.stage === "queued" || (otaData.stage === "downloading" && !otaData.image_size_known)) {
      progress.removeAttribute("value"); // unknown so far
    } else {
      progress.value = otaData.stage === "downloading" ? Number(withDefault(otaData.progress_percent, 0)) : 100;
    }
  }

  async function loadOta() {
    otaData = await requestJson("/api/ota", { method: "GET", timeoutMs: pollHttpTimeoutMs });
    renderOta();
    settleOta();
  }

  // The gateway restarts right after an update and gives the result only
  // once, so the answer can get lost. The installed version tells the rest.
  function settleOta() {
    if (!otaExpected || otaSubmitInFlight || otaIsActive()) {
      return;
    }
    const note = byId("ota-note");
    if (otaData.stage === "failed") {
      setNote(note, "otaFailed", true, { reason: reason(otaData.last_error || "failed") });
    } else if (otaExpected.version && otaData.current_version === otaExpected.version) {
      setNote(note, "otaDone", false);
    } else if (otaExpected.version && otaExpected.installed) {
      setNote(note, "otaRolledBack", true); // the new version did not start properly
    } else {
      setNote(note, "otaUnknown", false);
    }
    otaExpected = null;
  }

  async function pollOtaResult(requestId) {
    const startedAt = Date.now();
    while (Date.now() - startedAt <= otaPollTimeoutMs) {
      try {
        await loadOta();
        const result = await requestJson("/api/ota/result?request_id=" + requestId + "&_ts=" + Date.now(), {
          method: "GET",
          timeoutMs: pollHttpTimeoutMs,
        });
        if (result.ready) {
          return result;
        }
      } catch (error) {
        if (!isConnectionError(error)) {
          throw error;
        }
      }
      await sleep(500);
    }
    throw new Error("operation_timeout");
  }

  async function submitOta(event) {
    event.preventDefault();
    const note = byId("ota-note");
    const file = byId("ota-manifest").files[0];
    if (otaSubmitInFlight) {
      return;
    }
    if (!file) {
      setNote(note, "otaChooseFile", true);
      return;
    }
    otaSubmitInFlight = true;
    otaExpected = null;
    renderOta();
    setNote(note, "otaKeepPower", false);
    let started = null;
    try {
      let manifest = null;
      try {
        manifest = JSON.parse(await file.text());
      } catch (_error) {
        manifest = null; // not JSON: reported below
      }
      if (!manifest || typeof manifest.url !== "string") {
        throw refusal("not_manifest");
      }
      const accepted = await requestJson("/api/ota", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({
          url: manifest.url,
          target_version: manifest.version,
          sha256: manifest.sha256,
          project: manifest.project,
          board: manifest.board,
          chip_target: manifest.chip_target,
          min_schema: manifest.min_schema,
          allow_downgrade: manifest.allow_downgrade,
          signature_algo: manifest.signature_algo,
          signature_key_id: manifest.signature_key_id,
          signature: manifest.signature,
        }),
      });
      started = { version: String(manifest.version || ""), installed: false };
      const result = await pollOtaResult(extractRequestId(accepted));
      if (!result.ok) {
        started = null; // the gateway itself says that it failed
        throw refusal(result.error, "failed");
      }
      setNote(note, result.reboot_required ? "otaRestart" : "otaDone", false);
      if (result.reboot_required) {
        started.installed = true;
        otaExpected = started;
      }
    } catch (error) {
      if (started) {
        otaExpected = started; // only the answer is lost, see settleOta()
        return;
      }
      setNote(note, "otaFailed", true, { reason: reason(error) });
    } finally {
      otaSubmitInFlight = false;
      renderOta();
      loadOta().catch(logFailure);
    }
  }

  // --- Pages --------------------------------------------------------------

  const pages = {
    devices: [],
    network: [loadNetwork, loadSavedNetwork],
    updates: [loadOta],
    settings: [loadConfig],
  };
  let shownPage = "devices";
  let pollTimer = null;
  let pollCount = 0;

  function showPage() {
    const name = window.location.hash.slice(1);
    const next = Object.keys(pages).includes(name) ? name : "devices";
    const changed = shownPage !== next;
    shownPage = next;
    Object.keys(pages).forEach(function (page) {
      const link = document.querySelector('.nav a[href="#' + page + '"]');
      byId("page-" + page).hidden = page !== shownPage;
      if (page === shownPage) {
        link.setAttribute("aria-current", "page");
      } else {
        link.removeAttribute("aria-current");
      }
    });
    if (!sessionActive || !changed) {
      return;
    }
    window.scrollTo(0, 0);
    byId(shownPage + "-title").focus(); // announces the new page
    load(pages[shownPage]);
  }

  async function load(tasks) {
    // Sequential, NOT Promise.allSettled over the whole list.
    //
    // Firing these in parallel makes the browser open a separate connection
    // per request, and each one costs a full TLS handshake -- measured at
    // ~0.4s on this device, performed one at a time by the single HTTPS
    // server task. Five at once therefore spend seconds queueing before the
    // last even starts, and the 4s per-request timeout cancelled most of
    // them (visible in the browser as `network`, `status`, `config` and
    // `ota` all cancelled at exactly 4.00s).
    //
    // Run in sequence and the browser reuses one kept-alive connection for
    // all of them: one handshake instead of five. Measured end to end at
    // roughly one second for the whole set, against several seconds and
    // partial failure when parallel.
    let failure = null;
    for (const task of tasks) {
      try {
        await task();
      } catch (error) {
        logFailure(error);
        failure = failure || error;
      }
    }
    if (failure && sessionActive) {
      toast("loadFailed", true, { reason: reason(failure) });
    }
  }

  function startPolling() {
    if (pollTimer !== null) {
      return;
    }
    pollTimer = window.setInterval(function () {
      if (devicesLoadInFlight && Date.now() - devicesLoadInFlightSince > defaultHttpTimeoutMs + 2000) {
        log("device polling watchdog: reset stale in-flight flag");
        devicesLoadInFlight = false;
      }
      if (wifiBusy || !sessionActive) {
        return;
      }
      pollCount += 1;
      loadDevices()
        .then(() => (shownPage === "settings" && (channelIsMoving() || pollCount % 3 === 0) ? loadConfig() : undefined))
        .then(function () {
          if (otaIsActive() && !otaSubmitInFlight) {
            return loadOta(); // started before this page was opened
          }
          return pollCount % 10 === 0 ? loadNetwork() : undefined;
        })
        .catch(logFailure);
    }, 3000);
  }

  function renderAddressWarning() {
    const other = atOtherAddress();
    [["address-warning", "address-link"], ["app-address-warning", "app-address-link"]].forEach(function (ids) {
      byId(ids[0]).hidden = !other;
      byId(ids[1]).textContent = gatewayOrigin;
      byId(ids[1]).setAttribute("href", gatewayOrigin);
    });
  }

  // Everything on screen in the chosen language.
  function renderTexts() {
    document.documentElement.lang = language;
    document.querySelectorAll("[data-t]").forEach(function (element) {
      element.textContent = text(element.dataset.t);
    });
    document.querySelectorAll("[data-t-label]").forEach(function (element) {
      element.setAttribute("aria-label", text(element.dataset.tLabel));
    });
    document.querySelectorAll("[data-lang]").forEach(function (button) {
      button.setAttribute("aria-pressed", String(button.dataset.lang === language));
    });
    notes.forEach(function (note, element) {
      element.textContent = text(note.key, note.values);
    });
    renderGateTexts();
    renderDevices();
    renderNetwork();
    renderConfig();
    renderOta();
  }

  bind(joinUi.open, "click", openJoinDialog);
  bind(joinUi.form, "submit", submitJoin);
  bind(deviceUi.on, "click", () => setPower(shownInDialog(), true));
  bind(deviceUi.off, "click", () => setPower(shownInDialog(), false));
  bind(deviceUi.remove, "click", function () {
    const device = shownInDialog();
    deviceUi.removeForce.checked = !device.online || device.stale; // it will hardly answer
    showDevicePart(deviceUi.removeForm);
    deviceUi.title.focus();
  });
  ["remove-cancel", "name-cancel"].forEach(function (id) {
    bind(byId(id), "click", function () {
      showDevicePart(deviceUi.view);
      deviceUi.title.focus();
    });
  });
  bind(deviceUi.nameOpen, "click", openNameForm);
  bind(deviceUi.nameForm, "submit", saveDeviceName);
  bind(deviceUi.removeForm, "submit", removeDevice);
  document.querySelectorAll("dialog").forEach(function (dialog) {
    dialog.addEventListener("close", function () {
      document.body.append(toastElement);
      if (dialog === deviceUi.dialog) {
        shownDevice = null;
      }
    });
    dialog.querySelector("[data-close]").addEventListener("click", () => dialog.close());
  });
  bind(byId("network-refresh"), "click", checkNetwork);
  bind(byId("wifi-scan"), "click", searchHomeNetworks);
  bind(homeWifi.list, "change", () => updateNetworkFields(homeWifi));
  bind(byId("wifi-form"), "submit", submitHomeWifi);
  bind(byId("config-form"), "submit", submitConfig);
  bind(byId("config-form"), "input", function () {
    configEdited = true;
    setNote(byId("config-note"), "", false);
  });
  bind(byId("channel-form"), "submit", submitChannel);
  bind(byId("channel-select"), "change", function () {
    channelEdited = true;
    setNote(byId("channel-note"), "", false);
  });
  bind(byId("ota-form"), "submit", submitOta);
  bind(byId("ota-manifest"), "change", renderOta);

  // --- Sign-in ------------------------------------------------------------

  const loginForm = byId("login-form");
  const loginPassword = byId("login-password");
  const loginSubmit = byId("login-submit");
  const appRoot = byId("app-root");
  const logoutButtons = document.querySelectorAll("[data-logout]");
  const gate = {
    root: byId("login-gate"),
    title: byId("gate-title"),
    message: byId("login-message"),
    addressWarning: byId("address-warning"),
    addressLink: byId("address-link"),
    // One of these is shown at a time.
    views: {
      signIn: loginForm,
      setup: byId("setup-form"),
      press: byId("setup-press"),
      expired: byId("setup-expired"),
      wifi: byId("setup-wifi"),
      done: byId("setup-done"),
    },
  };
  const setup = {
    codeOk: byId("setup-code-ok"),
    codeRow: byId("setup-code-row"),
    code: byId("setup-code"),
    password: byId("setup-password"),
    repeat: byId("setup-repeat"),
    networks: byId("setup-networks"),
    rescan: byId("setup-rescan"),
    wifiSubmit: byId("setup-wifi-submit"),
    wifiSkip: byId("setup-wifi-skip"),
    openLink: byId("setup-open"),
    doneBack: byId("setup-done-back"),
  };
  const setupNetwork = wifiForm("setup", setup.networks);
  const setupPressMs = 120000;
  const setupPressPollMs = 1500;

  let gateState = { view: "signIn", message: "", values: {}, isError: false };

  function renderGateTexts() {
    gate.title.textContent = text(gateState.view + "Title");
    gate.message.textContent = text(gateState.message, gateState.values);
    gate.message.classList.toggle("error", gateState.isError);
  }

  function showMessage(key, isError, values) {
    gateState.message = key;
    gateState.values = values || {};
    gateState.isError = Boolean(isError);
    renderGateTexts();
    if (gateState.isError) {
      gate.root.scrollTop = 0; // the message is above the form
    }
  }

  function showGate(view, key, isError, values) {
    const changed = gateState.view !== view || gate.root.hidden;
    gateState.view = view;
    Object.keys(gate.views).forEach(function (name) {
      gate.views[name].hidden = name !== view;
    });
    gate.root.hidden = false;
    appRoot.hidden = true;
    if (gateState.view === "setup") {
      const fromLabel = Boolean(setupCode);
      setup.codeOk.hidden = !fromLabel;
      setup.codeRow.hidden = fromLabel;
    }
    document.querySelectorAll("dialog[open]").forEach((dialog) => dialog.close());
    renderAddressWarning();
    gate.addressWarning.hidden = gate.addressWarning.hidden || view === "done";
    gate.addressLink.setAttribute("href", gatewayOrigin + (setupCode ? "/#setup=" + setupCode : ""));
    showMessage(key, isError, values);
    if (view === "signIn") {
      loginPassword.focus();
    } else if (changed) {
      gate.root.scrollTop = 0;
      gate.title.focus(); // announces the new step
    }
  }

  // Commands are refused at any address but the gateway's own.
  function atOtherAddress() {
    return Boolean(gatewayOrigin) && window.location.origin !== gatewayOrigin;
  }

  function showLogin(key, isError, values) {
    sessionActive = false;
    csrfToken = "";
    showGate("signIn", key, isError, values);
  }

  // The label's QR code carries the device code after "#", which browsers do
  // not send. Take it and remove it from the address bar and this tab's
  // history. The browser's own list of visited pages may still keep it.
  function takeCodeFromAddress() {
    const match = /^#setup=([0-9a-fA-F]+)$/.exec(window.location.hash);
    if (!match) {
      return "";
    }
    window.history.replaceState(null, "", window.location.pathname + window.location.search);
    return match[1].toLowerCase();
  }

  let setupCode = takeCodeFromAddress();
  let bootstrapRun = 0; // a new value stops an older session check
  let setupAttempt = 0; // a new value stops the loop that waits for the button

  function startApp() {
    sessionActive = true;
    gate.root.hidden = true;
    appRoot.hidden = false;
    renderAddressWarning();
    logoutButtons.forEach((button) => (button.hidden = !csrfToken)); // development profile: no sessions
    showPage();
    startPolling();
    load([loadDevices, loadNetwork, loadSavedNetwork, loadConfig, loadOta]);
  }

  async function needsNetwork() {
    for (let attempt = 0; ; attempt += 1) {
      try {
        return !(await requestJson("/api/network")).connected;
      } catch (error) {
        log("network state unknown", error && error.message);
        if (attempt >= 2 || !isConnectionError(error)) {
          return false;
        }
        await sleep(600);
      }
    }
  }

  // Single entry point: the UI shows nothing until the device confirms a
  // session.
  //
  // The outcomes must be told apart, because they look identical to a user
  // otherwise. A 401 is the normal not-signed-in path; its X-Setup header
  // means that there is no administrator yet. A 404 means the development
  // profile, where the v1 auth routes do not exist. Any other failure is the
  // connection itself -- this device drops a small fraction of TLS
  // handshakes under load, and treating that as "not signed in" silently
  // threw the user back to the password prompt right after a successful
  // sign-in, which reads as the password having been ignored. Those get
  // retried, and if they keep failing they say so.
  //
  // `after` is "signIn" or "setup" when the user has just signed in: a gateway
  // without a network then gets the Wi-Fi step first.
  async function bootstrapSession(after) {
    const run = (bootstrapRun += 1);
    for (let attempt = 0; attempt < 4; attempt += 1) {
      try {
        const session = await requestJson("/api/v1/auth/session");
        if (run !== bootstrapRun) {
          return false;
        }
        csrfToken = String(withDefault(session && session.csrf_token, ""));
        sessionActive = true;
        const offerNetwork = Boolean(after) && (await needsNetwork());
        if (run !== bootstrapRun) {
          return false;
        }
        if (offerNetwork) {
          if (!atOtherAddress()) {
            showGate("wifi", "searching", false);
            searchNetworks();
            return true;
          }
          if (after === "setup") {
            showLogin("continueAtAddress", false);
            return true;
          }
        }
        if (sessionActive) {
          startApp();
        }
        return true;
      } catch (error) {
        if (run !== bootstrapRun) {
          return false;
        }
        const status = error && error.status;
        if (status === 401) {
          if (error.setup === "open") {
            showGate("setup", "setupIntro", false);
          } else if (error.setup) {
            showGate("expired", "expiredHelp", false);
          } else {
            setupCode = "";
            showLogin("", false);
          }
          return false;
        }
        if (status === 404) {
          log("auth routes absent, continuing without a session");
          startApp();
          return true;
        }
        log("session check failed, attempt", attempt + 1, error && error.message);
        if (attempt < 3) {
          await sleep(600);
          if (run !== bootstrapRun) {
            return false;
          }
        }
      }
    }
    showLogin("unreachable", true);
    window.setTimeout(function () {
      if (run === bootstrapRun) {
        bootstrapSession(after);
      }
    }, 2000);
    return false;
  }

  // Same reasoning as bootstrapSession(): a dropped handshake must not be
  // reported as a rejected password.
  async function signIn(password) {
    for (let attempt = 0; ; attempt += 1) {
      try {
        await requestJson("/api/v1/auth/login", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify({ password: password }),
        });
        return;
      } catch (error) {
        if (attempt >= 2 || (error && (error.status === 401 || error.status === 429))) {
          throw error;
        }
        await sleep(600);
      }
    }
  }

  // --- First-time setup ---------------------------------------------------

  function clearSetupSecrets() {
    setupCode = "";
    [setup.code, setup.password, setup.repeat].forEach(function (input) {
      input.value = "";
    });
    gate.addressLink.setAttribute("href", gatewayOrigin); // it carried the code
  }

  async function submitSetup(event) {
    event.preventDefault();
    const code = setupCode || setup.code.value.replace(/[\s:-]/g, "").toLowerCase();
    const password = setup.password.value;
    const body = JSON.stringify({ proof_of_possession: code, admin_password: password });
    if (!/^([0-9a-f]{2}){16,64}$/.test(code)) {
      setupCode = "";
      showGate("setup", "codeInvalid", true);
      return;
    }
    if (Array.from(password).length < 8) {
      showMessage("passwordShort", true);
      return;
    }
    if (byteLength(password) > 127 || byteLength(body) > 255) {
      showMessage("passwordLong", true); // the firmware's limits
      return;
    }
    if (password !== setup.repeat.value) {
      showMessage("passwordsDiffer", true);
      return;
    }

    // Send the request before asking for the button: the gateway checks the
    // code first, so a press is not spent on a wrong one.
    const attempt = (setupAttempt += 1);
    const deadline = Date.now() + setupPressMs;
    let reached = false;
    gate.views.setup.querySelector("button").disabled = true;
    try {
      while (attempt === setupAttempt) {
        try {
          await requestJson("/api/v1/provisioning/enroll", {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: body,
            timeoutMs: 15000,
          });
          if (attempt !== setupAttempt) {
            clearSetupSecrets();
            showLogin("pressedBeforeBack", false);
            return;
          }
          await finishSetup(password, true);
          return;
        } catch (error) {
          if (attempt !== setupAttempt && error.status !== 409) {
            return;
          }
          reached = Boolean(error.status);
          if (error.status === 403) {
            if (gateState.view !== "press") {
              showGate("press", "pressIntro", false);
            }
          } else if (error.status === 401) {
            setupCode = "";
            showGate("setup", "codeWrong", true);
            return;
          } else if (error.status === 409) {
            // Setup is closed: either its time is over, or an earlier answer
            // got lost and the password is already saved. Signing in tells.
            await finishSetup(password, false);
            return;
          } else if (error.status) {
            showGate("setup", "setupFailed", true);
            return;
          }
        }
        if (Date.now() > deadline) {
          showGate("setup", reached ? "pressTimeout" : "setupLost", true);
          return;
        }
        await sleep(setupPressPollMs);
      }
    } finally {
      gate.views.setup.querySelector("button").disabled = false;
    }
  }

  // Never throws: submitSetup() would take that for a failed enrollment.
  // `saved` is false when it is not known whether the gateway has the password.
  async function finishSetup(password, saved) {
    try {
      await signIn(password);
    } catch (error) {
      if (error && error.status === 503 && error.message === "capability_unavailable") {
        showGate("expired", "expiredHelp", false); // still no administrator
      } else if (!saved && isConnectionError(error)) {
        showGate("setup", "setupLost", true);
      } else {
        clearSetupSecrets();
        showLogin(saved ? "signInNow" : error && error.status === 401 ? "otherPassword" : "", false);
      }
      return;
    }
    clearSetupSecrets();
    await bootstrapSession("setup");
  }

  function setWifiBusy(busy) {
    [setup.rescan, setup.wifiSubmit].forEach(function (button) {
      button.disabled = busy;
    });
  }

  async function searchNetworks() {
    setWifiBusy(true);
    setup.networks.textContent = "";
    updateNetworkFields(setupNetwork);
    showMessage("searching", false);
    try {
      renderNetworks(setupNetwork, await scanNetworks());
      showMessage("chooseHomeNetwork", false);
    } catch (error) {
      log("setup scan failed", error && error.message);
      if (sessionActive) {
        renderNetworks(setupNetwork, []);
        showMessage("searchFailed", true);
      }
    } finally {
      setWifiBusy(false);
    }
  }

  function showWifiDone(ssid, lost) {
    const address = gatewayOrigin || window.location.origin;
    setup.openLink.textContent = address;
    setup.openLink.setAttribute("href", address);
    setup.doneBack.hidden = !lost;
    showGate("done", lost ? "connectLost" : "connected", false, { ssid: ssid });
  }

  async function submitSetupWifi(event) {
    event.preventDefault();
    const network = chosenNetwork(setupNetwork);
    if (network.error) {
      showMessage(network.error, true);
      return;
    }
    setWifiBusy(true);
    setup.wifiSkip.disabled = true;
    showMessage("connecting", false);
    try {
      const result = await connectNetwork(network.ssid, network.password, true);
      if (result.ok) {
        setupNetwork.password.value = "";
        showWifiDone(network.ssid, false);
      } else {
        showMessage("connectFailed", true);
      }
    } catch (error) {
      if (!sessionActive) {
        return; // the sign-in form is on screen
      }
      if (!isConnectionError(error)) {
        showMessage("connectFailed", true);
      } else {
        // The access point moves to the router's channel, so a phone often
        // drops off right when the gateway has connected.
        showWifiDone(network.ssid, true);
      }
    } finally {
      setWifiBusy(false);
      setup.wifiSkip.disabled = false;
    }
  }

  function bindShowPassword(checkbox, inputs) {
    bind(checkbox, "change", function () {
      inputs.forEach(function (input) {
        input.type = checkbox.checked ? "text" : "password";
      });
    });
  }

  document.querySelectorAll("[data-lang]").forEach(function (button) {
    button.addEventListener("click", function () {
      language = button.dataset.lang;
      try {
        window.localStorage.setItem("zgw-language", language);
      } catch (_error) {
        // storage is blocked: the choice lasts until the page closes
      }
      renderTexts();
    });
  });
  window.addEventListener("hashchange", function () {
    const code = takeCodeFromAddress();
    if (!code) {
      showPage();
    }
    const waiting = ["setup", "expired"].includes(gateState.view) && !gate.root.hidden;
    if (code && waiting) {
      setupCode = code;
      showGate(gateState.view, gateState.message, gateState.isError, gateState.values);
    }
  });
  bind(gate.views.setup, "submit", submitSetup);
  bindShowPassword(byId("setup-show"), [setup.password, setup.repeat]);
  bindShowPassword(byId("wifi-show"), [homeWifi.password]);
  bindShowPassword(byId("setup-wifi-show"), [setupNetwork.password]);
  bind(byId("setup-cancel"), "click", function () {
    setupAttempt += 1;
    showGate("setup", "setupIntro", false);
  });
  bind(byId("setup-recheck"), "click", function () {
    bootstrapSession();
  });
  bind(setup.networks, "change", () => updateNetworkFields(setupNetwork));
  bind(setup.rescan, "click", searchNetworks);
  bind(gate.views.wifi, "submit", submitSetupWifi);
  bind(setup.wifiSkip, "click", startApp);
  bind(setup.doneBack, "click", function () {
    showGate("wifi", "searching", false);
    searchNetworks();
  });

  async function signOut() {
    logoutButtons.forEach((button) => (button.disabled = true));
    try {
      await requestJson("/api/v1/auth/logout", { method: "POST" });
    } catch (error) {
      if (!error || error.status !== 401) {
        logoutButtons.forEach((button) => (button.disabled = false));
        toast("signOutFailed", true, { reason: reason(error) });
        return;
      }
    }
    window.location.reload(); // drops everything this page has loaded
  }
  logoutButtons.forEach((button) => bind(button, "click", signOut));

  bind(loginForm, "submit", async function (event) {
    event.preventDefault();
    const password = loginPassword.value;
    if (!password) {
      showLogin("enterPassword", true);
      return;
    }
    loginSubmit.disabled = true;
    bootstrapRun += 1;
    try {
      await signIn(password);
      loginPassword.value = "";
      await bootstrapSession("signIn");
    } catch (error) {
      const status = error && error.status;
      if (status === 429) {
        const seconds = error.retryAfter || 60;
        showLogin("tooManyAttempts", true, { seconds: seconds });
        await sleep(seconds * 1000);
        if (!sessionActive) {
          showLogin("tryNow", false);
        }
      } else if (status === 401) {
        showLogin("wrongPassword", true);
      } else if (error && error.message === "no_capacity") {
        showLogin("tooManySessions", true);
      } else {
        showLogin("signInFailed", true, { reason: reason(error) });
        if (isConnectionError(error)) {
          bootstrapSession(); // notices when the gateway is back
        }
      }
    } finally {
      loginSubmit.disabled = false;
    }
  });

  renderTexts();
  showPage();
  log("ui initialized");
  bootstrapSession();
})();
