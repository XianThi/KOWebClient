const CHROME_VERSIONS = [120, 121, 122, 123, 124, 125, 126, 127, 128, 129, 130, 131];
const FIREFOX_VERSIONS = [120, 121, 122, 123, 124, 125, 126, 127, 128, 129, 130, 131, 132];
const EDGE_VERSIONS = [120, 121, 122, 123, 124, 125, 126, 127, 128, 129, 130, 131];
const SAFARI_VERSIONS = ["17.0", "17.1", "17.2", "17.3", "17.4", "17.5", "18.0", "18.1"];

const WINDOWS_VERSIONS = [
    "Windows NT 10.0; Win64; x64",   // Win10/11 64-bit
    "Windows NT 10.0; WOW64",        // Win10 32-bit on 64-bit
    "Windows NT 10.0",               // Win10 32-bit
    "Windows NT 6.3; Win64; x64",    // Win8.1
];

const MAC_VERSIONS = [
    "Macintosh; Intel Mac OS X 10_15_7",
    "Macintosh; Intel Mac OS X 11_7_10",
    "Macintosh; Intel Mac OS X 12_7_6",
    "Macintosh; Intel Mac OS X 13_6_6",
    "Macintosh; Intel Mac OS X 14_6_1",
    "Macintosh; Intel Mac OS X 15_1_1",
];

const LINUX_DISTROS = [
    "X11; Linux x86_64",
    "X11; Ubuntu; Linux x86_64",
    "X11; Fedora; Linux x86_64",
    "X11; Debian; Linux x86_64",
];

const CHROME_PLATFORMS = [
    // [platform token, platform string]
    ...WINDOWS_VERSIONS.map(p => [p, "Windows"]),
    ...MAC_VERSIONS.map(p => [p, "macOS"]),
    ...LINUX_DISTROS.map(p => [p, "Linux"]),
];

const FIREFOX_PLATFORMS = [
    ...WINDOWS_VERSIONS.map(p => [p, "Windows"]),
    ...MAC_VERSIONS.map(p => [p, "macOS"]),
    ...LINUX_DISTROS.map(p => [p, "Linux"]),
];

const SAFARI_PLATFORMS = MAC_VERSIONS.map(p => [p, "macOS"]);

function pick(arr) {
    return arr[Math.floor(Math.random() * arr.length)];
}

function randomChromeMajor() {
    return pick(CHROME_VERSIONS);
}

function randomChromeBuild(major) {
    // Chrome build numarası major ile uyumlu olmalı; kabaca 0-200 arası.
    const minor = Math.floor(Math.random() * 100);
    const build = 6000 + Math.floor(Math.random() * 1000);
    const patch = Math.floor(Math.random() * 300);
    return `${major}.0.${build}.${patch}`;
}

function randomFirefoxVersion() {
    return pick(FIREFOX_VERSIONS);
}

function randomEdgeVersion() {
    return pick(EDGE_VERSIONS);
}

function randomSafariVersion() {
    return pick(SAFARI_VERSIONS);
}

// --- Chrome ---
function chromeUA() {
    const [platform, platformName] = pick(CHROME_PLATFORMS);
    const v = randomChromeMajor();
    // Chrome'un gerçek UA'sında sürüm major.minor.build.patch şeklinde; bizde basitleştirilmiş.
    const full = randomChromeBuild(v);
    let ua = `Mozilla/5.0 (${platform}) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/${full} Safari/537.36`;
    // "Edg/" yoksa gerçek Chrome.
    return ua;
}

// --- Edge (Chromium tabanlı) ---
function edgeUA() {
    const [platform, platformName] = pick(CHROME_PLATFORMS);
    const v = randomEdgeVersion();
    const full = randomChromeBuild(v);
    return `Mozilla/5.0 (${platform}) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/${full} Safari/537.36 Edg/${full}`;
}

// --- Firefox ---
function firefoxUA() {
    const [platform, platformName] = pick(FIREFOX_PLATFORMS);
    const v = randomFirefoxVersion();
    const full = `${v}.0`;
    // Firefox UA'sında platform token'ı Windows için "Windows NT ...; Win64; x64; rv:NNN.0" şeklinde.
    // Basit tutuyoruz.
    let p = platform;
    // Firefox Windows'ta "Win64; x64; rv:NNN.0" ekler; ama X11/Mac'te eklemez.
    if (platformName === "Windows") {
        p = `${platform}; rv:${v}.0`;
    } else {
        p = `${platform}; rv:${v}.0`;
    }
    return `Mozilla/5.0 (${p}) Gecko/20100101 Firefox/${full}`;
}

// --- Safari ---
function safariUA() {
    const [platform, platformName] = pick(SAFARI_PLATFORMS);
    const v = randomSafariVersion();
    const webkit = `605.1.15`; // Safari 17-18 için tipik WebKit sürümü
    const version = `Version/${v}`;
    return `Mozilla/5.0 (${platform}) AppleWebKit/${webkit} (KHTML, like Gecko) ${version} Safari/${webkit}`;
}

const UA_GENERATORS = [chromeUA, chromeUA, chromeUA, edgeUA, firefoxUA, safariUA]; // Chrome daha yaygın

function randomUserAgent() {
    return pick(UA_GENERATORS)();
}

// Belirli bir marka tercih etmek isterseniz:
function randomUserAgentFor(brand) {
    switch ((brand || "").toLowerCase()) {
        case "chrome": return chromeUA();
        case "edge": return edgeUA();
        case "firefox": return firefoxUA();
        case "safari": return safariUA();
        default: return randomUserAgent();
    }
}

// Basit test
if (require.main === module) {
    for (let i = 0; i < 10; i++) {
        console.log(randomUserAgent());
    }
}

module.exports = {
    randomUserAgent,
    randomUserAgentFor,
    chromeUA,
    edgeUA,
    firefoxUA,
    safariUA,
};