plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "com.perkthefox.station.overlay"
    compileSdk = 34
    defaultConfig {
        applicationId = "com.perkthefox.station.overlay"
        minSdk = 26
        targetSdk = 34
        versionCode = 1
        versionName = "1.0"
    }
    lint {
        // Only a system-started service. Adding a TV launcher activity would
        // incorrectly advertise an extra application on the home screen.
        disable += "MissingLeanbackLauncher"
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }
}

dependencies {
    testImplementation("junit:junit:4.13.2")
    testImplementation("org.json:json:20240303")
}
