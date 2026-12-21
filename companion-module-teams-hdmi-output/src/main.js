// Bitfocus Companion module for Teams-to-HDMIOutput-Tool
// Polls GET /api/state every 500 ms and sends commands to the REST API of the tool.
const { InstanceBase, InstanceStatus, runEntrypoint, Regex } = require('@companion-module/base')
const { getActions } = require('./actions')
const { getFeedbacks } = require('./feedbacks')
const { getPresets } = require('./presets')
const { getVariableDefinitions, getVariableValues } = require('./variables')

const POLL_MS = 500

class TeamsHdmiOutputInstance extends InstanceBase {
	constructor(internal) {
		super(internal)
		this.state = { outputs: [], inputsUsed: 0, inputsMax: 10 }
		this.presetsList = []
		this.pollTimer = null
		this.shapeKey = ''
		this.connected = false
	}

	async init(config) {
		this.config = config
		this.updateStatus(InstanceStatus.Connecting)
		this.updateDefinitions()
		this.startPolling()
	}

	async destroy() {
		this.stopPolling()
	}

	async configUpdated(config) {
		this.config = config
		this.stopPolling()
		this.updateStatus(InstanceStatus.Connecting)
		this.startPolling()
	}

	getConfigFields() {
		return [
			{
				type: 'static-text',
				id: 'info',
				width: 12,
				label: 'Information',
				value:
					'Remote control must be switched on in Teams-to-HDMIOutput-Tool (Settings › Remote control). For another computer also switch on network access there.',
			},
			{ type: 'textinput', id: 'host', label: 'Host', width: 8, default: '127.0.0.1', regex: Regex.HOSTNAME },
			{ type: 'number', id: 'port', label: 'Port', width: 4, default: 8765, min: 1, max: 65535 },
			{ type: 'textinput', id: 'token', label: 'API token (optional)', width: 12, default: '' },
		]
	}

	baseUrl() {
		const host = (this.config && this.config.host) || '127.0.0.1'
		const port = (this.config && this.config.port) || 8765
		return `http://${host}:${port}`
	}

	// one request to the tool; returns the JSON answer or throws
	async api(method, path, body) {
		const headers = {}
		if (this.config && this.config.token) headers['X-Api-Token'] = this.config.token
		if (body !== undefined) headers['Content-Type'] = 'application/json'
		const res = await fetch(this.baseUrl() + path, {
			method,
			headers,
			body: body !== undefined ? JSON.stringify(body) : undefined,
			signal: AbortSignal.timeout(2000),
		})
		let json = {}
		try {
			json = await res.json()
		} catch (e) {
			// no JSON
		}
		if (res.status === 401) {
			this.updateStatus(InstanceStatus.BadConfig, 'Wrong or missing API token')
			throw new Error('unauthorized')
		}
		if (!res.ok) throw new Error(json.error || `HTTP ${res.status}`)
		return json
	}

	// commands from actions: refresh right away so feedbacks follow without waiting for the next poll
	async command(method, path, body) {
		try {
			await this.api(method, path, body)
		} catch (e) {
			this.log('warn', `${method} ${path} failed: ${e.message}`)
		}
		await this.poll()
	}

	startPolling() {
		this.stopPolling()
		this.poll()
		this.pollTimer = setInterval(() => this.poll(), POLL_MS)
	}

	stopPolling() {
		if (this.pollTimer) clearInterval(this.pollTimer)
		this.pollTimer = null
	}

	async poll() {
		if (this.polling) return
		this.polling = true
		try {
			const state = await this.api('GET', '/api/state')
			let presets = this.presetsList
			// presets change rarely: every 10th poll is enough
			this.pollCount = ((this.pollCount || 0) + 1) % 10
			if (this.pollCount === 1 || !this.connected) presets = (await this.api('GET', '/api/presets')).presets || []
			this.applyState(state, presets)
			if (!this.connected) {
				this.connected = true
				this.updateStatus(InstanceStatus.Ok)
			}
		} catch (e) {
			if (this.connected || this.lastError !== e.message) {
				this.log('debug', `poll failed: ${e.message}`)
				if (e.message !== 'unauthorized') this.updateStatus(InstanceStatus.ConnectionFailure, e.message)
			}
			this.lastError = e.message
			this.connected = false
			this.setVariableValues({ connected: false })
		} finally {
			this.polling = false
		}
	}

	applyState(state, presets) {
		this.state = { outputs: state.outputs || [], inputsUsed: state.inputsUsed, inputsMax: state.inputsMax }
		this.presetsList = presets
		// number of outputs / inputs / names / presets changed: new dropdowns, variables and button presets
		const key = JSON.stringify({
			o: this.state.outputs.map((o) => [o.id, o.name, (o.inputs || []).map((i) => i.name)]),
			p: presets.map((p) => [p.id, p.name]),
		})
		if (key !== this.shapeKey) {
			this.shapeKey = key
			this.updateDefinitions()
		}
		this.setVariableValues(getVariableValues(this))
		this.checkFeedbacks()
	}

	updateDefinitions() {
		this.setActionDefinitions(getActions(this))
		this.setFeedbackDefinitions(getFeedbacks(this))
		this.setVariableDefinitions(getVariableDefinitions(this))
		this.setPresetDefinitions(getPresets(this))
	}

	output(id) {
		return this.state.outputs.find((o) => o.id === Number(id))
	}

	outputChoices() {
		if (this.state.outputs.length === 0) return [{ id: 1, label: 'Output 1' }]
		return this.state.outputs.map((o) => ({ id: o.id, label: `${o.id}: ${o.name}` }))
	}

	presetChoices() {
		return this.presetsList.map((p) => ({ id: p.id, label: p.name }))
	}
}

runEntrypoint(TeamsHdmiOutputInstance, [])
