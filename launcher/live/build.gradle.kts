plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

// The QR encodes only the public verification page. No activity or service
// from the launcher and no third-party binaries are part of this package.
val qr = layout.buildDirectory.dir("generated/qr")
val shareQr by tasks.registering(Sync::class) {
    from("../app/src/main/java") { include("com/openstation/launcher/QrGenerator.kt") }
    into(qr)
}
tasks.named("preBuild").configure { dependsOn(shareQr) }

android {
    namespace = "com.perkthefox.station.live"
    compileSdk = 34
    defaultConfig {
        applicationId = "com.perkthefox.station.live"
        minSdk = 26
        targetSdk = 34
        versionCode = 1
        versionName = "1.0"
    }
    buildTypes.getByName("debug") { isDebuggable = false }
    sourceSets.getByName("main") { java.srcDir(qr) }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }
    // This screen is only opened explicitly by settings or ADB.
    lint { disable += "MissingLeanbackLauncher" }
}

dependencies {
    testImplementation("junit:junit:4.13.2")
    testImplementation("org.json:json:20240303")
}
