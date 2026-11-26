plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "com.phonecam.app"
    compileSdk = 35

    defaultConfig {
        applicationId = "com.phonecam.app"
        minSdk = 26
        targetSdk = 35
        versionCode = 4
        versionName = "0.5.0"
    }

    buildTypes {
        release {
            isMinifyEnabled = false
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }
}

dependencies {
    // QR scanning UI provided by Google Play services (no camera code or permission of our own).
    implementation("com.google.android.gms:play-services-code-scanner:16.1.0")
}
