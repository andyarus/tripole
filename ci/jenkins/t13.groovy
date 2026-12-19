import hudson.init.InitMilestone
import hudson.model.Cause
import hudson.model.FreeStyleProject
import hudson.security.ACL
import hudson.security.FullControlOnceLoggedInAuthorizationStrategy
import hudson.security.HudsonPrivateSecurityRealm
import hudson.tasks.ArtifactArchiver
import hudson.tasks.Shell
import jenkins.model.Jenkins
import java.util.concurrent.TimeUnit

def j = Jenkins.get()
def authz = new FullControlOnceLoggedInAuthorizationStrategy()
authz.setAllowAnonymousRead(false)
j.setSecurityRealm(new HudsonPrivateSecurityRealm(false))
j.setAuthorizationStrategy(authz)
j.setNumExecutors(1)
def base = new File(System.getenv('T13_DIR'))
def job = j.createProject(FreeStyleProject.class, 'T13')
job.getBuildersList().add(new Shell('exec /bin/sh "$T13_DIR/build.sh"'))
def archiver = new ArtifactArchiver('evidence/*')
archiver.setOnlyIfSuccessful(false)
job.getPublishersList().add(archiver)
job.save()
// The startup hook itself must finish before the queue can dispatch work.
Thread.start('T13-controller') {
    int status = 1
    try {
        while (j.getInitLevel() != InitMilestone.COMPLETED) { Thread.sleep(200) }
        def context = ACL.as2(ACL.SYSTEM2)
        try {
            def results = new File(base, 'builds.tsv')
            results.text = "Jenkins\t${Jenkins.VERSION}\n"
            4.times {
                def task = job.scheduleBuild2(0, new Cause.RemoteCause('127.0.0.1', 'T13'))
                if (task == null) throw new IllegalStateException('T13 scheduling failed')
                def run = task.get(180, TimeUnit.SECONDS)
                results << "${run.getNumber()}\t${run.getResult()}\n"
                println "T13 #${run.getNumber()} ${run.getResult()}"
            }
            status = 0
        } finally {
            context.close()
        }
    } catch (Throwable ex) {
        ex.printStackTrace(System.err)
    } finally {
        System.exit(status)
    }
}
