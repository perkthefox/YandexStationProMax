plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

// Reuse the repository's existing art and pure helpers. No dependency on the
// legacy Application, activities, background services, player or credentials.
val shared = layout.buildDirectory.dir("generated/station")
val shareAssets by tasks.registering(Sync::class) {
    from("../app/src/main") {
        include(
            "java/com/openstation/launcher/QrGenerator.kt",
            "java/com/openstation/launcher/market/MarketImageLoader.kt",
            "assets/market_catalog.json",
            "java/com/openstation/launcher/StationAppsPolicy.kt",
            "res/drawable/ic_settings.xml",
            "res/drawable/ic_hw_apps.xml",
            "res/drawable/ic_hw_display.xml",
            "res/drawable/ic_sp_edit.xml",
            "res/drawable/ic_sp_alarm.xml",
            "res/drawable/ic_wave.xml",
            "res/drawable/ic_heart_filled.xml",
            "res/drawable/ic_prev.xml",
            "res/drawable/ic_next.xml",
            "res/drawable/ic_play.xml",
            "res/drawable/ic_pause.xml",
            "res/drawable/ic_sp_arrow_right.xml",
            "res/drawable/ic_sp_warn.xml",
            "res/drawable/ic_sp_check.xml",
            "res/drawable-nodpi/sprite_remote_hero.webp",
            "res/drawable-nodpi/sprite_station_hero.webp",
            "res/drawable/ic_dislike.xml",
            "res/drawable/ic_shuffle.xml",
            "res/drawable/ic_sp_antenna.xml",
            "res/drawable/ic_sp_download.xml",
            "res/drawable/ic_hw_speaker.xml",
            "res/drawable/ic_hw_eq.xml",
            "res/drawable/ic_hw_bluetooth.xml",
            "res/drawable/ic_home.xml",
            "res/drawable/ic_sp_dpad.xml",
            "res/drawable/ic_search.xml",
            "res/drawable/ic_hw_tv.xml",
            "res/drawable/ic_sp_cross.xml",
            "res/drawable/ic_refresh.xml",
            "res/drawable/ic_hw_info.xml",
            "res/drawable/ic_sp_note.xml",
            "res/drawable/ic_sp_folder.xml",
            "res/drawable/ic_sp_weather_*.xml",
            "res/drawable-nodpi/wall_desert_dusk.webp",
            "res/drawable-nodpi/wall_alpine_twilight.webp",
            "res/drawable-nodpi/wall_aurora_lagoon.webp"
        )
    }
    into(shared)
}
tasks.named("preBuild").configure { dependsOn(shareAssets) }

android {
    namespace = "com.openstation.launcher"
    compileSdk = 34
    defaultConfig {
        applicationId = "com.perkthefox.station.home"
        minSdk = 26
        targetSdk = 34
        versionCode = 1
        versionName = "1.0"
    }
    sourceSets.getByName("main") {
        java.srcDir(shared.map { it.dir("java") })
        res.srcDir(shared.map { it.dir("res") })
        assets.srcDir(shared.map { it.dir("assets") })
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
