plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
    id("org.jetbrains.kotlin.plugin.compose")
}

// Versão: o CI passa -PrcVersionName=1.2.N -PrcVersionCode=N.
val rcVersionName = (project.findProperty("rcVersionName") as String?) ?: "1.2.0"
val rcVersionCode = ((project.findProperty("rcVersionCode") as String?) ?: "100").toInt()
// Chave de assinatura fixa (do segredo do GitHub). Sem ela, assina com a chave de debug.
val rcKeystore = System.getenv("RC_KEYSTORE_FILE")

android {
    namespace = "com.remotecontrol.app"
    compileSdk = 35

    defaultConfig {
        applicationId = "com.remotecontrol.app"
        minSdk = 26
        targetSdk = 35
        versionCode = rcVersionCode
        versionName = rcVersionName
    }

    signingConfigs {
        if (rcKeystore != null) {
            create("release") {
                storeFile = file(rcKeystore)
                storeType = "pkcs12"
                storePassword = System.getenv("RC_KEYSTORE_PASSWORD")
                keyAlias = "remotecontrol"
                keyPassword = System.getenv("RC_KEYSTORE_PASSWORD")
            }
        }
    }
    buildTypes {
        release {
            isMinifyEnabled = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
            // Atualizações só instalam por cima se a assinatura for sempre a mesma.
            signingConfig = signingConfigs.getByName(if (rcKeystore != null) "release" else "debug")
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }
    buildFeatures {
        compose = true
        buildConfig = true
    }
}

dependencies {
    val composeBom = platform("androidx.compose:compose-bom:2025.04.00")
    implementation(composeBom)
    implementation("androidx.compose.ui:ui")
    implementation("androidx.compose.material3:material3")
    implementation("androidx.compose.material:material-icons-extended")
    implementation("androidx.compose.ui:ui-tooling-preview")
    debugImplementation("androidx.compose.ui:ui-tooling")

    implementation("androidx.core:core-ktx:1.15.0")
    implementation("androidx.activity:activity-compose:1.10.1")
    implementation("androidx.fragment:fragment-ktx:1.8.6")
    // Digital/rosto do celular para confirmar o login no PC.
    implementation("androidx.biometric:biometric:1.1.0")
    implementation("androidx.lifecycle:lifecycle-viewmodel-compose:2.8.7")
    implementation("androidx.lifecycle:lifecycle-runtime-compose:2.8.7")
    implementation("org.jetbrains.kotlinx:kotlinx-coroutines-android:1.10.1")
    // Leitor de QR code do Google Play Services (não precisa de permissão de câmera).
    implementation("com.google.android.gms:play-services-code-scanner:16.1.0")
}
