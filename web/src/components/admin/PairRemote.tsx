import { CheckCircle2, Loader2, Radio } from 'lucide-react'
import { useEffect, useState } from 'react'
import { api } from '@/api/client'
import { invalidate } from '@/api/hooks'
import { REMOTE_SCAN_TIMEOUT_S } from '@/api/constants'
import type { RemotePairStatus } from '@/api/types'
import { ErrorState } from '@/components/common'
import { Alert } from '@/components/ui/alert'
import { Button } from '@/components/ui/button'
import { PressCheck } from './PressCheck'

export function PairRemote({ paired }: { paired?: boolean }) {
  const [st, setSt] = useState<RemotePairStatus | null>(null)
  const [error, setError] = useState<unknown>(null)
  const scanning = st?.state === 'scanning'

  // A scan started elsewhere (another tab, a reload) keeps going on the hub: pick it up.
  useEffect(() => {
    let live = true
    api.remotePairStatus().then((s) => {
      if (live) setSt((current) => current ?? (s.state === 'scanning' ? s : { state: 'idle', paired: s.paired }))
    }, () => undefined)
    return () => {
      live = false
    }
  }, [])

  useEffect(() => {
    if (!scanning) return
    let live = true
    const t = setInterval(async () => {
      if (document.visibilityState !== 'visible') return
      try {
        const s = await api.remotePairStatus()
        if (!live) return
        setSt(s)
        if (s.state !== 'scanning') invalidate('status', 'remote')
      } catch (e) {
        if (!live) return
        setError(e)
        setSt(null) // stop polling; the error explains why
      }
    }, 1000)
    return () => {
      live = false
      clearInterval(t)
    }
  }, [scanning])

  const start = async () => {
    setError(null)
    try {
      setSt(await api.remotePairStart())
      invalidate('remote')
    } catch (e) {
      setError(e)
    }
  }
  const cancel = async () => {
    try {
      await api.remotePairCancel()
      setSt(await api.remotePairStatus())
    } catch (e) {
      setError(e)
      setSt(null)
    }
    invalidate('status', 'remote')
  }
  const hasEndpoint = paired || st?.paired
  const remaining = st?.remaining_s ?? REMOTE_SCAN_TIMEOUT_S
  const elapsed = Math.min(REMOTE_SCAN_TIMEOUT_S, Math.max(0, REMOTE_SCAN_TIMEOUT_S - remaining))

  return (
    <div className="grid gap-4">
      <p className="text-sm text-muted-foreground">
        {scanning ? 'Hold' : 'Start pairing, then hold'} <strong>Menu + Mute</strong> together for five seconds near Hubbo.
      </p>
      {error != null && <ErrorState error={error} />}
      {st?.state === 'found' ? (
        <>
          <Alert variant="success" title="Remote paired" />
          <PressCheck />
        </>
      ) : st?.state === 'timeout' ? (
        <Alert variant="error" title="Pairing timed out">
          Bring the remote close to Hubbo and try again.
        </Alert>
      ) : st?.state === 'stopped' ? (
        <Alert variant="info" title="Pairing stopped" />
      ) : null}
      <div className="flex flex-wrap items-center gap-3">
        {scanning ? (
          <>
            <Button variant="outline" onClick={cancel}>
              Cancel
            </Button>
            <span className="inline-flex items-center gap-2 text-sm" aria-live="polite">
              <Loader2 className="size-4 animate-spin text-primary" /> Pairing… {st.remaining_s !== undefined && `${st.remaining_s} s`}
            </span>
            <div
              role="progressbar"
              aria-label="Pairing progress"
              aria-valuemin={0}
              aria-valuemax={REMOTE_SCAN_TIMEOUT_S}
              aria-valuenow={elapsed}
              aria-valuetext={`${remaining} seconds left`}
              className="h-1.5 w-full overflow-hidden rounded-full bg-muted"
            >
              <div className="h-full bg-primary transition-[width] duration-1000 ease-linear" style={{ width: `${(elapsed / REMOTE_SCAN_TIMEOUT_S) * 100}%` }} />
            </div>
          </>
        ) : (
          <Button onClick={start}>
            <Radio /> {hasEndpoint ? 'Pair again' : 'Pair remote'}
          </Button>
        )}
        {hasEndpoint && !scanning && st?.state !== 'found' && (
          <span className="inline-flex items-center gap-1.5 text-sm text-muted-foreground">
            <CheckCircle2 className="size-4 text-success" /> Paired
          </span>
        )}
      </div>
    </div>
  )
}
