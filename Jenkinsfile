pipeline {
    agent { label 'linux && x86_64' }
    options {
        timeout(time: 50, unit: 'MINUTES')
        disableConcurrentBuilds()
    }
    parameters {
        booleanParam(name: 'FULL', defaultValue: false,
                     description: 'AArch64 по файлам, ASan с UBSan, отдельный TSan')
        booleanParam(name: 'BUILD_VIEWER', defaultValue: false,
                     description: 'Добавить Qt 6.4+ к нативной сборке Release')
        booleanParam(name: 'LOAD', defaultValue: false,
                     description: 'Проверить 6000 архивных записей за 10 минут')
    }
    environment {
        TRP_CI_RUN = "jenkins-${BUILD_NUMBER}"
    }
    stages {
        stage('Linux x86-64') {
            steps {
                sh '''
                    if [ "$BUILD_VIEWER" = true ]; then
                        export TRIPOLE_VIEWER=ON
                    fi
                    sh ./scripts/ci.sh release
                '''
            }
        }
        stage('Full') {
            when { expression { params.FULL } }
            parallel {
                stage('ASan + UBSan') {
                    steps { sh 'sh ./scripts/ci.sh asan' }
                }
                stage('TSan') {
                    steps { sh 'sh ./scripts/ci.sh tsan' }
                }
                stage('AArch64 replay') {
                    steps { sh 'sh ./scripts/ci.sh arm' }
                }
            }
        }
        stage('Load') {
            when { expression { params.LOAD } }
            steps { sh 'sh ./scripts/ci.sh load' }
        }
    }
    post {
        always {
            script {
                def root = "build-ci-${env.TRP_CI_RUN}"
                archiveArtifacts artifacts: "${root}/*/check.log,${root}/*/junit.xml,${root}/arm/arm.json,${root}/load/load.json,${root}/release/tripole,${root}/arm/tripole,${root}/release/viewer/tripole-viewer,${root}/release/viewer/*.qml,tests/cases.json,vectors/*.trp",
                                 fingerprint: true, allowEmptyArchive: true
                junit testResults: "${root}/*/junit.xml", allowEmptyResults: false,
                      skipPublishingChecks: true
            }
        }
        cleanup {
            dir("build-ci-${env.TRP_CI_RUN}") { deleteDir() }
        }
    }
}
