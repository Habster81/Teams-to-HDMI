// Variables: program input per output, running state, connection
function getVariableDefinitions(self) {
	const defs = [{ variableId: 'connected', name: 'Connected to the tool' }]
	for (const o of self.state.outputs) {
		defs.push({ variableId: `output_${o.id}_name`, name: `Output ${o.id}: name` })
		defs.push({ variableId: `output_${o.id}_program`, name: `Output ${o.id}: program input (number)` })
		defs.push({ variableId: `output_${o.id}_program_name`, name: `Output ${o.id}: program input (name)` })
		defs.push({ variableId: `output_${o.id}_running`, name: `Output ${o.id}: running` })
		defs.push({ variableId: `output_${o.id}_audio_source`, name: `Output ${o.id}: audio from input (0 = none)` })
		defs.push({ variableId: `output_${o.id}_audio_setting`, name: `Output ${o.id}: audio source setting (auto or input)` })
		defs.push({ variableId: `output_${o.id}_audio_fallback`, name: `Output ${o.id}: audio from a fallback input` })
		for (const i of o.inputs || [])
		{
			defs.push({ variableId: `output_${o.id}_input_${i.id}_name`, name: `Output ${o.id}: name of input ${i.id}` })
			if (i.type === 'ndi')
				defs.push({ variableId: `output_${o.id}_active_speaker_source`, name: `Output ${o.id}: Active Speaker NDI source (empty = automatic)` })
		}
	}
	return defs
}

function getVariableValues(self) {
	const v = { connected: true }
	for (const o of self.state.outputs) {
		v[`output_${o.id}_name`] = o.name
		v[`output_${o.id}_program`] = o.program
		v[`output_${o.id}_program_name`] = o.programName
		v[`output_${o.id}_running`] = !!o.running
		v[`output_${o.id}_audio_source`] = o.audio ? o.audio.source : 0
		v[`output_${o.id}_audio_setting`] = o.audio ? o.audio.setting : 'auto'
		v[`output_${o.id}_audio_fallback`] = !!(o.audio && o.audio.fallback)
		for (const i of o.inputs || []) {
			v[`output_${o.id}_input_${i.id}_name`] = i.name
			if (i.type === 'ndi') v[`output_${o.id}_active_speaker_source`] = i.source
		}
	}
	return v
}

module.exports = { getVariableDefinitions, getVariableValues }
