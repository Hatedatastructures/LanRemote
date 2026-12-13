package main

import (
	"log"
	"os"
	"path/filepath"

	"golang.org/x/sys/windows/svc"
)

type ScmService struct{ Path string }

func (S ScmService) Execute(_ []string, Changes <-chan svc.ChangeRequest, Status chan<- svc.Status) (bool, uint32) {
	Status <- svc.Status{State: svc.StartPending, WaitHint: 10000}
	File, Err := os.OpenFile(filepath.Join(filepath.Dir(S.Path), "logs", "turn.log"), os.O_CREATE|os.O_APPEND|os.O_WRONLY, 0600)
	if Err != nil {
		return true, 1
	}
	defer File.Close()
	Logger := log.New(File, "", log.LstdFlags|log.LUTC)
	C, Err := ReadConfig(S.Path)
	if Err != nil {
		Logger.Print("configuration failed")
		return true, 2
	}
	Server, Err := StartTURN(&C)
	if Err != nil {
		Logger.Print("listener startup failed")
		return true, 3
	}
	State := svc.Status{State: svc.Running, Accepts: svc.AcceptStop | svc.AcceptShutdown}
	Status <- State
	Logger.Print("TURN ready")
	for Req := range Changes {
		switch Req.Cmd {
		case svc.Interrogate:
			Status <- State
		case svc.Stop, svc.Shutdown:
			Status <- svc.Status{State: svc.StopPending, WaitHint: 5000}
			if Err := Server.Close(); Err != nil {
				Logger.Print("shutdown failed")
				return true, 4
			}
			Logger.Print("TURN stopped")
			return false, 0
		}
	}
	Server.Close()
	return false, 0
}

func RunService(Path string) error { return svc.Run("LanRemoteTurn", ScmService{Path}) }
